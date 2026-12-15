// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "PostProcess/LensDistortion.h"
#include "PostProcess/PostProcessEndpoints.h"
#include "ScreenPass.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "MotionVectorsVisualization.generated.h"

class FViewInfo;

namespace UE::Renderer::ViewModes
{
	class IRenderTargetViewModeCompositor;
}

/** FResponse::Data of PostProcess.MotionVectors. */
USTRUCT(meta = (PythonType))
struct FMotionVectorsVisualizationResponseData
{
	GENERATED_BODY()

	/** The encoding of the Color output, which is the encoding of the post processing chain's scene color. */
	UPROPERTY(meta = (PythonReadOnly))
	EDisplayColorEncoding Encoding = EDisplayColorEncoding::OutputDevice;
};

/** How PostProcess.MotionBlur.Velocity colors each pixel by its velocity. The values are the shader's VisualizeMode. */
UENUM(meta = (PythonType))
enum class EMotionBlurVisualizationColor : uint8
{
	/** Gray, tinted yellow where velocity was rendered. */
	VelocityRendered,
	/** Hue from the direction, value from the magnitude, with a color wheel legend in the top left corner. */
	Direction,
	/** Plasma color map of the magnitude, with a legend in the top left corner. */
	Magnitude,
};

/** FRequest::Parameters of PostProcess.MotionBlur.Velocity. */
USTRUCT(meta = (PythonType))
struct FMotionBlurVisualizationParameters
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadWrite))
	EMotionBlurVisualizationColor Color = EMotionBlurVisualizationColor::VelocityRendered;

	/** Whether to darken the colors with a world space checkerboard. */
	UPROPERTY(meta = (PythonReadWrite))
	bool bCheckerboard = true;
};

struct FVisualizeMotionVectorsInputs
{
	FScreenPassTexture SceneColor;
	FScreenPassTexture SceneDepth;
	FScreenPassTexture SceneVelocity;

	// [Optional] Lens distortion applied on the scene color.
	FLensDistortionLUT LensDistortionLUT;
};

namespace UE::Renderer::MotionVectors
{
	inline const FLazyName VisualizationEndpoint(TEXT("PostProcess.MotionVectors"));
	inline const FLazyName PixelAnimationEndpoint(TEXT("PostProcess.MotionVectors.PixelAnimation"));

	/** The output of PostProcess.MotionVectors and PostProcess.MotionVectors.PixelAnimation. */
	inline const FLazyName VisualizationEndpointOutput(TEXT("Color"));

	bool IsVisualizationEndpointRequested(TConstArrayView<FViewInfo> Views);

	void RespondToEndpointRequests(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FVisualizeMotionVectorsInputs& Inputs, EDisplayColorEncoding SceneColorEncoding);
}

namespace UE::Renderer::MotionBlur
{
	inline const FLazyName VelocityEndpoint(TEXT("PostProcess.MotionBlur.Velocity"));

	/** The output of PostProcess.MotionBlur.Velocity. */
	inline const FLazyName VelocityEndpointOutput(TEXT("Color"));
}

/**
 * Draws the VisualizeMotionVectors, VisualizeReprojection and VisualizeMotionBlur show flags
 */
namespace UE::Renderer::MotionVectors::ViewModes
{
	TUniquePtr<UE::Renderer::ViewModes::IRenderTargetViewModeCompositor> CreateRenderTargetCompositor();

	/** The parameters of the view modes' PostProcess.MotionBlur.Velocity requests, from r.MotionBlur.Visualize and r.MotionBlur.VisualizeDebugInformation. */
	FMotionBlurVisualizationParameters GetMotionBlurVisualizationParameters();
}
