// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "RenderResource.h"
#include "RHIResources.h"

#define UE_API RENDERASSETS_API

class UTextureLODSettings;

/** The values the shared sampler states take from the world texture group and the global mip bias. */
struct FSharedSamplerStateSettings
{
	ESamplerFilter Filter = SF_Point;
	/** 0 uses r.MaxAnisotropy */
	int32 MaxAnisotropy = 0;
	float MipBias = 0.0f;

	/**
	 * Reads them on the game thread, since the settings are a UObject: from the world group of the settings, or, with
	 * none (no device profile is active yet), from the defaults of a group that no profile sets.
	 */
	static UE_API FSharedSamplerStateSettings Read(const UTextureLODSettings* TextureLODSettings);
};

/** A sampler state that takes its filter mode and anisotropy from the world texture group. */
class FSharedSamplerState : public FRenderResource
{
public:
	FSamplerStateRHIRef SamplerStateRHI;
	bool bWrap;
	/** Set before the state is initialized, and on the render thread before it is next made; InitRHI reads only these */
	FSharedSamplerStateSettings Settings;

	FSharedSamplerState(bool bInWrap, const FSharedSamplerStateSettings& InSettings) :
		bWrap(bInWrap),
		Settings(InSettings)
	{}

	UE_API virtual void InitRHI(FRHICommandListBase& RHICmdList) override;

	virtual void ReleaseRHI() override
	{
		SamplerStateRHI.SafeRelease();
	}
};

/** Sampler state using Wrap addressing and taking filter mode from the world texture group. */
extern UE_API FSharedSamplerState* Wrap_WorldGroupSettings;

/** Sampler state using Clamp addressing and taking filter mode from the world texture group. */
extern UE_API FSharedSamplerState* Clamp_WorldGroupSettings;

/** Initializes the shared sampler states, with the settings of the active device profile. Game thread only. */
extern UE_API void InitializeSharedSamplerStates();

/**
 * Makes the shared sampler states again, with the settings the active device profile and the global mip bias have now:
 * the settings are read here, on the game thread, and the states are made with them on the render thread.
 */
UE_API void RefreshSharedSamplerStates();

/**
 * The RHI sampler states of Wrap_WorldGroupSettings and Clamp_WorldGroupSettings.
 * Before they are initialized (or in a process that never initializes them), static trilinear states while the RHI is up, else null.
 */
UE_API void GetWorldGroupSamplerStates(FRHISamplerState*& OutWrap, FRHISamplerState*& OutClamp);

#undef UE_API
