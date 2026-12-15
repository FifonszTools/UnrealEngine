// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "RenderResource.h"
#include "RHIResources.h"

#define UE_API RENDERASSETS_API

/** A sampler state that takes its filter mode and anisotropy from the world texture group. */
class FSharedSamplerState : public FRenderResource
{
public:
	FSamplerStateRHIRef SamplerStateRHI;
	bool bWrap;

	FSharedSamplerState(bool bInWrap) :
		bWrap(bInWrap)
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

/** Initializes the shared sampler states. */
extern UE_API void InitializeSharedSamplerStates();

/**
 * The RHI sampler states of Wrap_WorldGroupSettings and Clamp_WorldGroupSettings.
 * Before they are initialized (or in a process that never initializes them), static trilinear states while the RHI is up, else null.
 */
UE_API void GetWorldGroupSamplerStates(FRHISamplerState*& OutWrap, FRHISamplerState*& OutClamp);

#undef UE_API
