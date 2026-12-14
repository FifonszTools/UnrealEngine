// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/EnumClassFlags.h"

/** Features that request the HZB on the mobile renderer. */
enum class EMobileHZBRequesters : uint8
{
	None = 0,
	AmbientOcclusion = 1 << 0,
	InstanceOcclusionCulling = 1 << 1,
	ScreenSpaceReflections = 1 << 2,
};
ENUM_CLASS_FLAGS(EMobileHZBRequesters);

/**
 * Mobile HZB decision, made once in FMobileSceneRenderer::InitViews. Building the HZB samples scene depth after the main pass,
 * so it also decides whether scene depth is stored; consumers read this instead of upgrading depth storage themselves.
 */
struct FMobileHZBDepthDecision
{
	EMobileHZBRequesters Requesters = EMobileHZBRequesters::None;

	bool ShouldRenderHZB() const { return Requesters != EMobileHZBRequesters::None; }
	bool RequiresStoredDepth() const { return ShouldRenderHZB(); }
};

/** How the frame stores the mobile GBuffer, which decides what passes after the base pass can read. */
enum class EMobileGBufferStorage : uint8
{
	/** No GBuffer (mobile forward). */
	None,
	/** Memoryless GBuffer, only readable inside the single pass (framebuffer fetch or subpass input). */
	TileLocal,
	/** Stored GBuffer, sampleable by later passes. */
	Stored,
};

/** The mobile GBuffer is stored instead of memoryless (FSceneTexturesConfig::SetupMobileGBufferFlags). Deferred only. */
inline bool ShouldStoreMobileGBuffer(bool bDeferredShading, bool bRequiresMultiPass, bool bIsDumpingFrame, bool bRequireSeparateViewPass)
{
	return bDeferredShading && (bRequiresMultiPass || bIsDumpingFrame || bRequireSeparateViewPass);
}

inline EMobileGBufferStorage GetMobileGBufferStorage(bool bDeferredShading, bool bStoreGBuffer)
{
	return !bDeferredShading ? EMobileGBufferStorage::None : (bStoreGBuffer ? EMobileGBufferStorage::Stored : EMobileGBufferStorage::TileLocal);
}

/**
 * Mobile AO runs on the full depth prepass, before the main color pass, unless deferred multipass can run it after the decals
 * (where the stored GBuffer is sampleable). Compute SSAO also runs before the main pass, alongside the base pass.
 */
inline bool ShouldRenderMobileAmbientOcclusionBeforeMainPass(bool bIsFullDepthPrepassEnabled, bool bDeferredShading, bool bRequiresMultiPass, bool bSSAOUsesCompute)
{
	return bIsFullDepthPrepassEnabled && (!bDeferredShading || !bRequiresMultiPass || bSSAOUsesCompute);
}

/** How the mobile renderer is set up for this frame, committed once in FMobileSceneRenderer::InitViews (TPipelineState, as the deferred renderer's FPerViewPipelineState).
 * TPipelineState checks that members are set in declaration order, so a member may only be derived from members declared before it. */
struct FMobileFrameConfiguration
{
	/** Mobile deferred shading (IsMobileDeferredShadingEnabled). */
	bool bDeferredShading;
	/** Full depth prepass (EarlyZPassMode DDM_AllOpaque or DDM_AllOpaqueNoVelocity). */
	bool bIsFullDepthPrepassEnabled;
	/** Scene depth is also written to a color attachment (SceneDepthAux). */
	bool bRequiresSceneDepthAux;
	/** Tonemapping runs as a subpass of the main pass. */
	bool bTonemapSubpass;
	/** Shadows are read from the screen space shadow mask (FMobileSceneRenderer::UsesShadowMask). */
	bool bUsesShadowMask;
	/** The screen space shadow mask is rendered. */
	bool bRequiresShadowProjections;
	/** Features that request the HZB, and so stored scene depth. */
	FMobileHZBDepthDecision HZBDepthDecision;
	/** Mobile AO renders this frame, whatever the method (SSAO or GTAO) */
	bool bMobileSSAO;
	/** Mobile SSR is enabled for a view (HZB requester ScreenSpaceReflections). */
	bool bMobileSSR;
	/** Scene color rendering is split into several render passes (FMobileSceneRenderer::RequiresMultiPass). */
	bool bRequiresMultiPass;
	/** Scene depth is stored after the main pass instead of discarded or memoryless. */
	bool bKeepDepthContent;
	/** Distance field AO is rendered. */
	bool bEnableDistanceFieldAO;
	/** The GBuffer is stored instead of memoryless (ShouldStoreMobileGBuffer). */
	bool bStoreGBuffer;
	/** GBuffer storage, from bDeferredShading and bStoreGBuffer. */
	EMobileGBufferStorage GBufferStorage;
	/** Mobile AO runs before the main color pass (ShouldRenderMobileAmbientOcclusionBeforeMainPass). */
	bool bAmbientOcclusionBeforeMainPass;
};
