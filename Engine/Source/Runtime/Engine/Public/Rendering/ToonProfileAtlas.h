// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "RHIFwd.h"
#include "RHIShaderPlatform.h"
#include "Templates/RefCounting.h"

#define UE_API ENGINE_API

#define MAX_TOON_PROFILE_COUNT 256

class FRDGBuilder;
class UToonProfile;
struct FGuid;
struct FToonProfileStruct;
struct IPooledRenderTarget;

namespace UE::Materials { class FMaterialProfileType; }

// The toon profile atlas: one texture with a slice per toon profile that a material uses, which the renderer samples.
namespace ToonProfile
{
// Atlas - Initializes or updates the contents of the toon profile texture.
UE_API void UpdateToonProfileTextureAtlas(FRDGBuilder& GraphBuilder, EShaderPlatform ShaderPlatform);

// Atlas - Returns the toon profile texture if it exists, or null.
UE_API FRHITexture* GetToonProfileTextureAtlas();

// Atlas - Returns the toon profile texture if it exists, or black.
UE_API FRHITexture* GetToonProfileTextureAtlasWithFallback();

// Profile - Initializes or updates the contents of the toon profile texture.
UE_API int32 AddOrUpdateProfile(const UToonProfile* InProfile, const FGuid& InGuid, const FToonProfileStruct InSettings);

// Profile - Returns the toon profile ID for a given toon Profile object in [0, 255]
UE_API float GetToonProfileId(const UToonProfile* In);

struct FToonProfileAtlasVisualizationData
{
	struct FToonProfileAtlasEntry
	{
		FString AssetName;
		uint32 SliceIndex;
		/** The slice isn't rendered with the entry's current profile, settings and texture resolutions yet. It is when the atlas is next updated. */
		bool bStale = false;
	};
	TArray<FToonProfileAtlasEntry> ToonProfileEntries;
	TRefCountPtr<IPooledRenderTarget> ToonProfileAtlasTexture;
	uint32 ToonProfileCountUpdateThisFrame = 0;
};
UE_API FToonProfileAtlasVisualizationData GetToonProfileAtlasVisualizationData();

const UE::Materials::FMaterialProfileType* GetMaterialProfileType();
}

#undef UE_API
