// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MobilePipelineState.h"
#include "RenderGraphResources.h"
#include "SceneTextureUniformParameters.h"
#include "Substrate/Substrate.h"

class FViewInfo;
struct FSceneTextures;
struct FShaderCompilerEnvironment;

/** Whether a pass may read the GBuffer, chosen by the renderer that schedules it so a consumer never upgrades storage to get it.
 *  Shader side: GBufferAccess.ush. */
enum class EGBufferAccess : uint8
{
	/** Not readable at this point of the frame (before the base pass, tile-local or memoryless GBuffer, forward). Consumers reconstruct from depth. */
	NotAvailable,
	/** Sampleable through the scene texture uniform buffer (desktop or mobile GBuffer) or the Substrate uniform buffer. */
	Sampled,
};

/** GBuffer access of one pass: the access plus the bindings the GBufferAccess.ush readers use. */
struct FGBufferAccessParameters
{
	EGBufferAccess Access = EGBufferAccess::NotAvailable;

	/** Scene texture uniform buffer as set up by the caller for this point of the frame; also provides scene depth. */
	FSceneTextureShaderParameters SceneTextures;

	/** Substrate global uniform buffer. */
	TRDGUniformBufferRef<FSubstrateGlobalUniformParameters> Substrate = nullptr;

	/** Desktop GBufferA as a texture, only set when Access == Sampled on the desktop renderer without Substrate. */
	FRDGTextureRef GBufferA = nullptr;
};

/** GBuffer access parameters for a pass from the calling renderer's scene textures, with the access the caller chose. */
FGBufferAccessParameters GetGBufferAccessParameters(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FSceneTextures& SceneTextures, EGBufferAccess Access);

/** Mobile GBuffer access of a pass, from the frame's GBuffer storage (FMobileFrameConfiguration::GBufferStorage) and whether the pass
 *  runs after the base pass wrote the GBuffer. A tile-local GBuffer can't be sampled by later passes. */
inline EGBufferAccess GetMobileGBufferAccess(EMobileGBufferStorage GBufferStorage, bool bAfterBasePass)
{
	return (bAfterBasePass && GBufferStorage == EMobileGBufferStorage::Stored) ? EGBufferAccess::Sampled : EGBufferAccess::NotAvailable;
}

/** Representation facts the GBufferAccess.ush readers need in a consumer's environment: on the mobile deferred GBuffer, whether it stores the
 *  shading model id (as the mobile base pass writes it). For consumers outside the mobile lighting passes, which set it per permutation. */
void ModifyGBufferAccessCompilationEnvironment(EShaderPlatform Platform, FShaderCompilerEnvironment& OutEnvironment);
