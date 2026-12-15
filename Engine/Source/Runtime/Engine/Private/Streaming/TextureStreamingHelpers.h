// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
TextureStreamingHelpers.h: Definitions of classes used for texture streaming.
=============================================================================*/

#pragma once

#include "CoreMinimal.h"
#include "Stats/Stats.h"
#include "HAL/IConsoleManager.h"
#include "Misc/MemStack.h"
#include "RenderAssetUpdate.h"
#include "Engine/TextureDefines.h"
#include "Streaming/RenderAssetStreamingStats.h"
#include "ProfilingDebugging/CsvProfilerConfig.h"

class AActor;
class UStreamableRenderAsset;

/**
 * Streaming stats
 */

DECLARE_CYCLE_STAT_EXTERN(TEXT("Renderable Asset Streaming Game Thread Update Time"), STAT_RenderAssetStreaming_GameThreadUpdateTime,STATGROUP_Streaming, );


// Streaming Details

DECLARE_CYCLE_STAT_EXTERN(TEXT("AddToWorld Time"),STAT_AddToWorldTime,STATGROUP_StreamingDetails, );
DECLARE_CYCLE_STAT_EXTERN(TEXT("RemoveFromWorld Time"),STAT_RemoveFromWorldTime,STATGROUP_StreamingDetails, );
DECLARE_CYCLE_STAT_EXTERN(TEXT("UpdateLevelStreaming Time"),STAT_UpdateLevelStreamingTime,STATGROUP_StreamingDetails, );
DECLARE_CYCLE_STAT_EXTERN(TEXT("Manage LevelsToConsider"), STAT_ManageLevelsToConsider, STATGROUP_StreamingDetails, );
DECLARE_CYCLE_STAT_EXTERN(TEXT("Volume Streaming Tick"),STAT_VolumeStreamingTickTime,STATGROUP_StreamingDetails, );
DECLARE_CYCLE_STAT_EXTERN(TEXT("UpdateStreamingState Time"), STAT_UpdateStreamingState, STATGROUP_StreamingDetails, );
DECLARE_DWORD_COUNTER_STAT_EXTERN(TEXT("Streaming Volumes"),STAT_VolumeStreamingChecks,STATGROUP_StreamingDetails, );



extern float GLightmapStreamingFactor;
extern float GShadowmapStreamingFactor;
extern bool GNeverStreamOutRenderAssets;

//@DEBUG:
// Set to 1 to log all dynamic component notifications
#define STREAMING_LOG_DYNAMIC		0
// Set to 1 to log when we change a view
#define STREAMING_LOG_VIEWCHANGES	0
// Set to 1 to log when levels are added/removed
#define STREAMING_LOG_LEVELS		0
// Set to 1 to log textures that are canceled by CancelForcedTextures()
#define STREAMING_LOG_CANCELFORCED	0

#if PLATFORM_SUPPORTS_TEXTURE_STREAMING
extern TAutoConsoleVariable<int32> CVarSetTextureStreaming;
#endif

extern TAutoConsoleVariable<float> CVarStreamingBoost;
extern TAutoConsoleVariable<float> CVarStreamingMinBoost;
extern TAutoConsoleVariable<int32> CVarStreamingUseFixedPoolSize;
extern TAutoConsoleVariable<int32> CVarStreamingPoolSize;
extern TAutoConsoleVariable<int32> CVarStreamingCheckBuildStatus;
extern TAutoConsoleVariable<int32> CVarStreamingUseMaterialData;
extern TAutoConsoleVariable<int32> CVarStreamingNumStaticComponentsProcessedPerFrame;
extern TAutoConsoleVariable<int32> CVarStreamingDefragDynamicBounds;
extern TAutoConsoleVariable<float> CVarStreamingMaxTextureUVDensity;
extern TAutoConsoleVariable<int32> CVarStreamingLowResHandlingMode;

struct FRenderAssetStreamingSettings
{
	// How to handle assets with too many missing MIPs or LODs
	enum ELowResHandlingMode
	{
		LRHM_DoNothing,
		LRHM_LoadBeforeRegular,			// Use higher IO priority than regular streaming requests
		COUNT,							// Note: this value used to be LRHM_LoadBeforeAsyncPrecache, but this is no longer used. We keep a placeholder here so as not to break cvar int casting (behaves the same as LRHM_LoadBeforeRegular)
	};

	FRenderAssetStreamingSettings()
	{
		// Make sure padding bytes don't have random values
		FMemory::Memset(this, 0, sizeof(FRenderAssetStreamingSettings));
		Update();
	}

	void Update();

	FORCEINLINE bool operator ==(const FRenderAssetStreamingSettings& Rhs) const { return FMemory::Memcmp(this, &Rhs, sizeof(FRenderAssetStreamingSettings)) == 0; }
	FORCEINLINE bool operator !=(const FRenderAssetStreamingSettings& Rhs) const { return FMemory::Memcmp(this, &Rhs, sizeof(FRenderAssetStreamingSettings)) != 0; }


	float MaxEffectiveScreenSize;
	int32 MaxTempMemoryAllowed;
	int32 DropMips;
	int32 HLODStrategy;
	float HiddenPrimitiveScale;
	float PerTextureBiasViewBoostThreshold;
	float MaxHiddenPrimitiveViewBoost;
	int32 GlobalMipBias;
	int32 PoolSize;
	int32 MeshPoolSize;
	int32 VirtualTexturePoolSize;
	bool bLimitPoolSizeToVRAM;
	bool bUseNewMetrics;
	bool bFullyLoadUsedTextures;
	bool bFullyLoadMeshes;
	bool bUseAllMips;
	bool bUsePerTextureBias;
	bool bUseMaterialData;
	int32 MinMipForSplitRequest;
	int32 MaxMipsPerStreamIn;
	float MinLevelRenderAssetScreenSize;
	float MaxTextureUVDensity;
	int32 MaterialQualityLevel;
	int32 FramesForFullUpdate;
	ELowResHandlingMode LowResHandlingMode;
	bool bMipCalculationEnablePerLevelList;
	bool bPrioritizeMeshLODRetention;
	int32 VRAMPercentageClamp;

	bool bStressTest;
	static int32 ExtraIOLatencyRayTracing;

	// Cached values of 
	bool HighPriorityLoad_Texture[TEXTUREGROUP_MAX];

protected:

};

typedef TArray<int32, TMemStackAllocator<> > FStreamingRequests;
typedef TArray<const UStreamableRenderAsset*, TInlineAllocator<12> > FRemovedRenderAssetArray;

#define NUM_BANDWIDTHSAMPLES 512
#define NUM_LATENCYSAMPLES 512

/** Streaming priority: Linear distance factor from 0 to MAX_STREAMINGDISTANCE. */
#define MAX_STREAMINGDISTANCE	10000.0f
#define MAX_MIPDELTA			5.0f
#define MAX_LASTRENDERTIME		90.0f

#ifndef UE_WITH_RENDER_ASSET_STREAMING_CSV_STATS
#define UE_WITH_RENDER_ASSET_STREAMING_CSV_STATS UE_BUILD_TEST
#endif

class UPrimitiveComponent;
class FDynamicRenderAssetInstanceManager;
template<typename T>
class FAsyncTask;
class FRenderAssetStreamingMipCalcTask;


struct FStreamingRenderAsset;
struct FStreamingContext;
struct FStreamingHandlerTextureBase;
struct FTexturePriority;

// Helper to access the level bStaticComponentsRegisteredInStreamingManager flag.
extern bool OwnerLevelHasRegisteredStaticComponentsInStreamingManager(const class AActor* Owner);

// Texture usage csv stats. Kept out of shipping builds;
#ifndef UE_WITH_TEXTURE_USAGE_CSV_STATS
#define UE_WITH_TEXTURE_USAGE_CSV_STATS (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)
#endif

#if UE_WITH_TEXTURE_USAGE_CSV_STATS
class UTexture;

/**
 * Texture tracking for the TextureStreaming csv stats (implemented in StreamingManagerTexture.cpp).
 */
namespace UE::TextureUsageCsvStats
{
	/** False in the editor, commandlets, dedicated servers and -nullrhi. */
	bool IsEnabled();

	/** Registers a texture; called from UTexture::PostLoad. */
	void OnTextureLoaded(UTexture* Texture);

	/** Unregisters a texture registered by OnTextureLoaded; called from UTexture::BeginDestroy. */
	void OnTextureDestroyed(UTexture* Texture);
}
#endif // UE_WITH_TEXTURE_USAGE_CSV_STATS
