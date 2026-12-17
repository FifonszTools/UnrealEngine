// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#pragma once

#include "CoreMinimal.h"
#include "GameTime.h"
#include "HDRHelper.h"
#include "RendererInterface.h"
#include "Rendering/RenderingCommon.h"
#include "Rendering/SlateRendererTypes.h"
#include "Rendering/ShaderResourceManager.h"
#include "Rendering/DrawElements.h"
#include "Rendering/RenderingPolicy.h"
#include "Layout/Clipping.h"
#include "SlateElementVertexBuffer.h"
#include "SlateRHIResourceManager.h"
#include "Shader.h"
#include "GlobalShader.h"
#include "Engine/TextureLODSettings.h"
#include "SlateRHISceneDraw.h"

class FSlateFontServices;
class FSlateRHIResourceManager;
class FSlatePostProcessor;
class UDeviceProfile;
class FSlateElementPS;
class FSlateMaterialShaderPS;
class FSlateMaterialShaderVS;
struct FMaterialShaderTypes;
struct IPooledRenderTarget;

class FSlateRHIRenderingPolicy final : public FSlateRenderingPolicy
{
public:
	FSlateRHIRenderingPolicy(TSharedRef<FSlateFontServices> InSlateFontServices, TSharedRef<FSlateRHIResourceManager> InResourceManager);

	virtual TSharedRef<FSlateShaderResourceManager> GetResourceManager() const override { return ResourceManager; }
	virtual bool IsVertexColorInLinearSpace() const override { return false; }

	FSlateRHIResourceManager& GetResourceManagerRHI() const { return ResourceManager.Get(); }

	virtual void AddSceneAt(FSceneInterface* Scene, int32 Index) override;
	virtual void ClearScenes() override;

private:
	TSharedRef<FSlateRHIResourceManager> ResourceManager;
};

struct FSlateElementsBuffers
{
	FRDGBuffer* VertexBuffer = nullptr;
	FRDGBuffer* IndexBuffer = nullptr;
};

FSlateElementsBuffers BuildSlateElementsBuffers(FRDGBuilder& GraphBuilder, FSlateBatchData& BatchData);

struct FSlateDrawElementsPassInputs
{
	FRDGTexture* StencilTexture = nullptr;
	FRDGTexture* ElementsTexture = nullptr;
	FRDGTexture* SceneViewportTexture = nullptr;
	ERenderTargetLoadAction ElementsLoadAction = ERenderTargetLoadAction::ENoAction;
	FSlateElementsBuffers ElementsBuffers;
	// CPU-side final vertex data matching ElementsBuffers.VertexBuffer; used to compute a batch's screen rect by
	// VertexOffset (which, post fill, indexes the final buffer - not the batch's SourceVertices).
	const FSlateVertexArray* FinalVertices = nullptr;
	FMatrix44f ElementsMatrix;
	FVector2f ElementsOffset = FVector2f::Zero();
	FIntRect SceneViewRect;
	/** The view materials see, in elements texture pixels, when it isn't SceneViewRect (flat draws); one with no area is ignored. Unlike SceneViewRect, custom drawers never see it. */
	FIntRect MaterialViewRect;
	FIntPoint CursorPosition = FIntPoint::ZeroValue;
	FGameTime Time;
	EDisplayColorGamut HDRDisplayColorGamut = EDisplayColorGamut::sRGB_D65;
	float HDRPaperWhiteInNits = UE_HDR_REFERENCE_WHITE_NITS;
	float HDRMaximumLuminanceInNits = UE_HDR_DEFAULT_MAX_LUMINANCE_NITS;
	ESlatePostRT UsedSlatePostBuffers = ESlatePostRT::None;
	float ViewportScaleUI = 1.0f;
	bool bWireframe = false;
	bool bElementsTextureIsHDRDisplay = false;
	/** The elements texture is composited into HDR output. */
	bool bElementsTextureIsHDRComposite = false;
	/** The elements texture is composited over the SDR scene in SceneViewportTexture. */
	bool bElementsTextureIsSDRComposite = false;
	bool bAllowGammaCorrection = true;
	bool bAllowColorDeficiencyCorrection = true;
	/** Skip material batches whose shaders are still loading (see r.PSOPrecache.SkipSlateMaterialDrawOnPSOStillCompiling). Off for render targets that may be kept across frames, where a skipped batch could stay missing. */
	bool bAllowSkipDrawWhileShadersLoad = true;
	/** Scene draws: consecutive batch ranges, each projected with its own matrix instead of ElementsMatrix and limited to its own rect. */
	TConstArrayView<UE::SlateRHI::FSceneDrawItem> SceneItems;
};

void AddSlateDrawElementsPass(
	FRDGBuilder& GraphBuilder,
	const FSlateRHIRenderingPolicy& RenderingPolicy,
	const FSlateDrawElementsPassInputs& Inputs,
	TConstArrayView<FSlateRenderBatch> RenderBatches,
	int32 FirstBatchIndex,
    TInterval<int32> LayerRange = TInterval<int32>(std::numeric_limits<int32>::min(), std::numeric_limits<int32>::max()));
