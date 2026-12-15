// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/MathFwd.h"
#include "ScreenPass.h"
#include "UObject/ObjectMacros.h"

#include "ColorGradingScopes.generated.h"

class FRDGBuilder;
class FRDGTexture;
class FViewInfo;
class FRDGTextureSRV;
enum EShaderPlatform : uint16;

// The draw parameters are reflected so the PostProcess.ColorScopes.* endpoints can take them as request parameters. USTRUCTs can't be
// declared in a namespace, so each scope's namespace aliases its struct as FDrawParameters.

USTRUCT(meta = (PythonType))
struct FColorParadeDrawParameters
{
	GENERATED_BODY()

	// If false, the channels are overlayed on top of eachother (waveform instead of parade)
	UPROPERTY(meta = (PythonReadWrite))
	bool bDrawSeparateColumnPerChannel = true;
	// If false, the graph is grayscale
	UPROPERTY(meta = (PythonReadWrite))
	bool bColorize = true;
	// If true, columns with NaNs and Infs are highlighted in the graph
	UPROPERTY(meta = (PythonReadWrite))
	bool bHighlightNaNsAndInfs = true;

	// Range of values that is plotted on the Y-axis
	UPROPERTY(meta = (PythonReadWrite))
	float MinValue = 0.0f;
	UPROPERTY(meta = (PythonReadWrite))
	float MaxValue = 1.0f;

	// Parameters to control how the histogram values are tonemapped to graph colors
	UPROPERTY(meta = (PythonReadWrite))
	float Brightness = 50.0f;
	UPROPERTY(meta = (PythonReadWrite))
	float Gamma = 1.0f / 2.2f;
	UPROPERTY(meta = (PythonReadWrite))
	float DesaturationPower = 2.5f;
};

USTRUCT(meta = (PythonType))
struct FVectorScopeDrawParameters
{
	GENERATED_BODY()

	// If false, the graph is grayscale
	UPROPERTY(meta = (PythonReadWrite))
	bool bColorize = true;

	// Include only pixel values with luminance in a certain range
	UPROPERTY(meta = (PythonReadWrite))
	float LuminanceFilterMin = 0;
	UPROPERTY(meta = (PythonReadWrite))
	float LuminanceFilterMax = 1;

	// Parameters to control how the histogram values are tonemapped to graph colors
	UPROPERTY(meta = (PythonReadWrite))
	float Brightness = 50.0f;
	UPROPERTY(meta = (PythonReadWrite))
	float Gamma = 1.0f / 2.2f;
	UPROPERTY(meta = (PythonReadWrite))
	float DesaturationPower = 2.5f;
};

USTRUCT(meta = (PythonType))
struct FColorHistogramDrawParameters
{
	GENERATED_BODY()

	// If false, the channels are overlayed on top of eachother
	UPROPERTY(meta = (PythonReadWrite))
	bool bDrawSeparateRowPerChannel = true;
	// If false, the graph is grayscale
	UPROPERTY(meta = (PythonReadWrite))
	bool bColorize = true;

	// Range of values that is plotted on the Y-axis
	UPROPERTY(meta = (PythonReadWrite))
	float MinValue = 0.0f;
	UPROPERTY(meta = (PythonReadWrite))
	float MaxValue = 1.0f;
};

namespace UE::ColorParade
{
	using FDrawParameters = FColorParadeDrawParameters;

	bool IsPlatformSupported(EShaderPlatform Platform);

	void Draw(
		FRDGBuilder& GraphBuilder,
		FRDGTextureSRV* InputSRV, FIntRect InputViewRect,
		FRDGTexture* Output, FIntRect OutputViewRect,
		const FDrawParameters& Parameters);

	inline void Draw(
		FRDGBuilder& GraphBuilder,
		FRDGTextureSRV* InputSRV, FIntRect InputViewRect,
		FRDGTexture* Output, FIntRect OutputViewRect)
	{
		FDrawParameters DrawParameters{};
		Draw(GraphBuilder, InputSRV, InputViewRect, Output, OutputViewRect, DrawParameters);
	}
} // namespace UE::ColorParade

namespace UE::VectorScope
{
	using FDrawParameters = FVectorScopeDrawParameters;

	bool IsPlatformSupported(EShaderPlatform Platform);

	void Draw(
		FRDGBuilder& GraphBuilder,
		FRDGTextureSRV* InputSRV, FIntRect InputViewRect,
		FRDGTexture* Output, FIntRect OutputViewRect,
		const FDrawParameters& Parameters);

	inline void Draw(
		FRDGBuilder& GraphBuilder,
		FRDGTextureSRV* InputSRV, FIntRect InputViewRect,
		FRDGTexture* Output, FIntRect OutputViewRect)
	{
		FDrawParameters DrawParameters{};
		Draw(GraphBuilder, InputSRV, InputViewRect, Output, OutputViewRect, DrawParameters);
	}
} // namespace UE::VectorScope

namespace UE::ColorHistogram
{
	using FDrawParameters = FColorHistogramDrawParameters;

	bool IsPlatformSupported(EShaderPlatform Platform);

	void Draw(
		FRDGBuilder& GraphBuilder,
		FRDGTextureSRV* InputSRV, FIntRect InputViewRect,
		FRDGTexture* Output, FIntRect OutputViewRect,
		const FDrawParameters& Parameters);

	inline void Draw(
		FRDGBuilder& GraphBuilder,
		FRDGTextureSRV* InputSRV, FIntRect InputViewRect,
		FRDGTexture* Output, FIntRect OutputViewRect)
	{
		FDrawParameters DrawParameters{};
		Draw(GraphBuilder, InputSRV, InputViewRect, Output, OutputViewRect, DrawParameters);
	}
} // namespace UE::ColorHistogram
