// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "OverridePassSequence.h"
#include "Engine/BlendableInterface.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "PostProcess/PostProcessMaterialInputs.h"

/** True if a requested BufferMaterials.* or PostProcess.Material endpoint renders a material in the view. */
bool IsPostProcessMaterialEndpointRequested(const FViewInfo& View);

namespace UE::Renderer::Requests
{
	class FRequest;
}

class FSceneRendererBase;
enum ESceneTextureId : int;

/**
 * A view's post process material endpoint requests across its render. PostProcess.Material is offered before the first blendable
 * location (SceneColorBeforeFog) runs, so each location answers the requests of its materials; the requests of the locations that
 * didn't run fail after the render.
 */
struct FPostProcessMaterialEndpointState
{
	/** The offered PostProcess.Material requests whose blendable location hasn't run yet. */
	TArray<const UE::Renderer::Requests::FRequest*, TInlineAllocator<1>> PendingMaterialRequests;

	/** The after-tonemapping materials run on SDR-referred color, converted back to HDR afterwards (AfterTonemapMaterialsToHDR). */
	ESDRReferredEncoding SDRReferredEncodingAfterTonemapping = ESDRReferredEncoding::None;

	/** How scene color is encoded after tonemapping, as for PostProcess.SceneColor. */
	EDisplayColorEncoding SceneColorEncodingAfterTonemapping = EDisplayColorEncoding::OutputDevice;
};

/**
 * True if a material the view renders for endpoints reads the scene texture, for passes that only produce it for buffer visualization
 * (e.g. screen space ambient occlusion) or that leave it undefined otherwise (e.g. custom stencil nothing writes).
 */
bool IsSceneTextureReadByPostProcessMaterialEndpoints(const FViewInfo& View, ESceneTextureId SceneTexture);

/** True if a material the view renders for endpoints reads a GBuffer scene texture, which mobile otherwise keeps memoryless. */
bool IsGBufferReadByPostProcessMaterialEndpoints(const FViewInfo& View);

/** True if the view renders a material at the blendable location for endpoints, for passes that only build its inputs for them. */
bool HasPostProcessMaterialEndpointsAt(const FViewInfo& View, EBlendableLocation Location);

/**
 * Inputs for the material chain at Location. The endpoint materials there run after the chain, to see the User Scene Textures it writes, and read
 * the chain's input, so the chain mustn't write into its input then.
 */
FPostProcessMaterialInputs PreserveInputForPostProcessMaterialEndpoints(const FViewInfo& View, EBlendableLocation Location, FPostProcessMaterialInputs Inputs);

/** The encoding of the after-tonemapping materials' color, given which of the passes converting it to HDR output after them run. */
ESDRReferredEncoding GetSDRReferredEncoding(bool bAfterTonemapMaterialsToHDR, bool bSDRSceneToHDR);

/** The view's endpoint state, owned by the scene renderer for the render. */
FPostProcessMaterialEndpointState& GetPostProcessMaterialEndpointState(const FSceneRendererBase& SceneRenderer, int32 ViewIndex);

/**
 * Renders the materials of the BufferMaterials.* and PostProcess.Material requests at the blendable location into their own
 * textures, with the inputs a material of the post process chain gets there, and answers the requests.
 */
void AddPostProcessMaterialEndpointPasses(
	FRDGBuilder& GraphBuilder,
	const FViewInfo& View,
	int32 ViewIndex,
	const EBlendableLocation Location,
	const FPostProcessMaterialInputs& PostProcessMaterialInputs,
	FPostProcessMaterialEndpointState& State);
