// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Math/Color.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Attribute.h"
#include "Styling/SlateBrush.h"
#include "Styling/StyleColors.h"
#include "Templates/UnrealTemplate.h"
#include "Types/SlateEnums.h"

#include "AudioToolkitFillPainterSettings.generated.h"

// How a toolkit widget's paintable layer is colored.
UENUM(BlueprintType)
enum class EAudioWidgetToolkitFillMode : uint8
{
	Solid,
	Gradient,
	Brush,

	// Slate-only: hidden from UMG/Blueprint since it needs a code-injected IAudioToolkitProceduralFill.
	Procedural UMETA(Hidden)
};

// Shape of a layer's gradient: the axis the bands run along, or a radial ramp.
// Auto follows the widget travel direction for value fills, the sweep for arcs, and vertical for plain backgrounds.
// Over an unrolled arc, Horizontal runs along the sweep and Vertical radially from the inner edge.
// Radial radiates circularly from the center, the ramp ending at the Gradient Endpoint setting; over an arc it runs from the inner edge, like Vertical.
UENUM(BlueprintType)
enum class EAudioWidgetToolkitGradientMode : uint8
{
	Auto,
	Horizontal,
	Vertical,
	Radial
};

// One stop of a fill gradient.
// Position is 0 (low end of the range) to 1 (full).
USTRUCT(BlueprintType)
struct FAudioWidgetToolkitGradientStop
{
	GENERATED_BODY()

	FAudioWidgetToolkitGradientStop() = default;

	FAudioWidgetToolkitGradientStop(const FLinearColor& InColor, const float InPosition)
		: Color(InColor)
		, Position(InPosition)
	{
	}

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	FLinearColor Color = FLinearColor::White;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float Position = 0.0f;
};

// Default settings
namespace UE::Audio::WidgetToolkit::FillPainterSettingsDefaults
{
	constexpr bool bShowFill = true;
	constexpr bool bGammaCorrection = true;

	inline FLinearColor GetDefaultFillColor()
	{
		return FStyleColors::Recessed.GetSpecifiedColor();
	}

	inline TArray<FAudioWidgetToolkitGradientStop> GetDefaultGradientStops()
	{
		return {
			{ FLinearColor(0.00f, 0.05f, 0.00f), 0.00f },
			{ FLinearColor(0.10f, 1.00f, 0.10f), 0.75f },
			{ FLinearColor(0.90f, 0.90f, 0.10f), 0.90f },
			{ FLinearColor(1.00f, 0.50f, 0.00f), 0.95f },
			{ FLinearColor(1.00f, 0.00f, 0.00f), 1.00f }
		};
	}
}

// A paintable layer's fill configuration.
// The reflected counterpart of FAudioToolkitFillPainterSettingsSlate - keep the two structs in sync.
USTRUCT(BlueprintType)
struct FAudioToolkitFillPainterSettings
{
	GENERATED_BODY()

	FAudioToolkitFillPainterSettings() = default;

	explicit FAudioToolkitFillPainterSettings(const FLinearColor& InColor)
		: Color(InColor)
	{
	}

	explicit FAudioToolkitFillPainterSettings(const EAudioWidgetToolkitFillMode InFillMode)
		: FillMode(InFillMode)
	{
	}

	// Whether to draw the fill.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style")
	bool bShowFill = UE::Audio::WidgetToolkit::FillPainterSettingsDefaults::bShowFill;

	// How the layer is drawn.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (DisplayName = "Fill Mode", EditCondition = "bShowFill", EditConditionHides))
	EAudioWidgetToolkitFillMode FillMode = EAudioWidgetToolkitFillMode::Solid;

	// Color of the fill (solid mode).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (DisplayName = "Color", EditCondition = "bShowFill && FillMode == EAudioWidgetToolkitFillMode::Solid", EditConditionHides))
	FLinearColor Color = UE::Audio::WidgetToolkit::FillPainterSettingsDefaults::GetDefaultFillColor();

	// Gradient color stops, anchored to the layer's full travel (gradient mode).
	// Position: 0 = travel start, 1 = travel end.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (DisplayName = "Gradient Stops", EditCondition = "bShowFill && FillMode == EAudioWidgetToolkitFillMode::Gradient", EditConditionHides))
	TArray<FAudioWidgetToolkitGradientStop> GradientStops = UE::Audio::WidgetToolkit::FillPainterSettingsDefaults::GetDefaultGradientStops();

	// Brush drawn as the fill (brush mode).
	// Its image can be a plain texture, or a UI-domain material - a material can be animated (driven by the Time node or by material parameters).
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (DisplayName = "Brush", EditCondition = "bShowFill && FillMode == EAudioWidgetToolkitFillMode::Brush", EditConditionHides))
	FSlateBrush Brush;

	// Whether brush and procedural content is gamma corrected when drawn.
	// Off suits content whose pixels already hold display colors, such as a spectrogram's color map.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (DisplayName = "Gamma Correction", EditCondition = "bShowFill && FillMode == EAudioWidgetToolkitFillMode::Brush", EditConditionHides))
	bool bGammaCorrection = UE::Audio::WidgetToolkit::FillPainterSettingsDefaults::bGammaCorrection;

	// Shape and direction of the gradient.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (DisplayName = "Gradient Mode", EditCondition = "bShowFill && FillMode == EAudioWidgetToolkitFillMode::Gradient", EditConditionHides))
	EAudioWidgetToolkitGradientMode GradientMode = EAudioWidgetToolkitGradientMode::Auto;

	// Fraction of the way to the farthest edge (an arc's outer edge) where the last gradient stop lands.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Style", meta = (DisplayName = "Gradient Endpoint", ClampMin = "0.0", ClampMax = "2.0", EditCondition = "bShowFill && FillMode == EAudioWidgetToolkitFillMode::Gradient && GradientMode == EAudioWidgetToolkitGradientMode::Radial", EditConditionHides))
	float GradientEndpoint = 1.0f;
};

// Gradient helpers shared by the fill painters and the widgets that feed them.
namespace UE::Audio::WidgetToolkit::FillPainterSettingsUtils
{
	// Sorts gradient stops into the ascending Position order painting assumes; authored arrays are in add order.
	inline void SortGradientStops(TArray<FAudioWidgetToolkitGradientStop>& InOutStops)
	{
		InOutStops.StableSort([](const FAudioWidgetToolkitGradientStop& InA, const FAudioWidgetToolkitGradientStop& InB) { return InA.Position < InB.Position; });
	}

	// Orientation a gradient mode resolves to; Auto and Radial (which has no linear orientation) fall back to InAutoOrientation.
	inline EOrientation ResolveGradientMode(const EAudioWidgetToolkitGradientMode InGradientMode, const EOrientation InAutoOrientation)
	{
		if (InGradientMode == EAudioWidgetToolkitGradientMode::Auto || InGradientMode == EAudioWidgetToolkitGradientMode::Radial)
		{
			return InAutoOrientation;
		}

		return InGradientMode == EAudioWidgetToolkitGradientMode::Horizontal ? Orient_Horizontal : Orient_Vertical;
	}

	// Color of a gradient stop stack at InFraction (0..1 of the fill range).
	// Interpolates between the surrounding stops and clamps outside the outermost ones.
	// Stops are expected in ascending Position order.
	inline FLinearColor SampleGradientStops(const TConstArrayView<FAudioWidgetToolkitGradientStop> InStops, const float InFraction)
	{
		if (InStops.IsEmpty())
		{
			return FLinearColor::White;
		}

		if (InFraction <= InStops[0].Position)
		{
			return InStops[0].Color;
		}

		for (int32 Index = 1; Index < InStops.Num(); ++Index)
		{
			if (InFraction > InStops[Index].Position)
			{
				continue;
			}

			const FAudioWidgetToolkitGradientStop& PreviousStop = InStops[Index - 1];
			const FAudioWidgetToolkitGradientStop& NextStop     = InStops[Index];

			const float Span  = NextStop.Position - PreviousStop.Position;
			const float Alpha = Span > 0.0f ? (InFraction - PreviousStop.Position) / Span : 1.0f;

			return FMath::Lerp(PreviousStop.Color, NextStop.Color, Alpha);
		}

		return InStops.Last().Color;
	}
}

namespace UE::Audio::WidgetToolkit
{
	// One paintable layer's fill configuration.
	// The reflected counterpart is FAudioToolkitFillPainterSettings - keep the two structs in sync.
	struct FAudioToolkitFillPainterSettingsSlate
	{
		TAttribute<bool> bShowFill = FillPainterSettingsDefaults::bShowFill;
		TAttribute<EAudioWidgetToolkitFillMode> FillMode = EAudioWidgetToolkitFillMode::Solid;
		TAttribute<FLinearColor> Color;
		// Painting assumes ascending Position order; a bound getter must supply pre-sorted stops.
		TAttribute<TArray<FAudioWidgetToolkitGradientStop>> GradientStops;
		FSlateBrush Brush;
		bool bGammaCorrection = FillPainterSettingsDefaults::bGammaCorrection;
		TAttribute<EAudioWidgetToolkitGradientMode> GradientMode = EAudioWidgetToolkitGradientMode::Auto;
		TAttribute<float> GradientEndpoint = 1.0f;

		// Copies the reflected fill settings into this mirror.
		// Only overwrites settings that are not bound attributes.
		void SetFrom(const FAudioToolkitFillPainterSettings& InFill)
		{
			Brush = InFill.Brush;
			bGammaCorrection = InFill.bGammaCorrection;

			if (!bShowFill.IsBound())
			{
				bShowFill = InFill.bShowFill;
			}

			if (!FillMode.IsBound())
			{
				FillMode = InFill.FillMode;
			}

			if (!Color.IsBound())
			{
				Color = InFill.Color;
			}

			if (!GradientStops.IsBound())
			{
				TArray<FAudioWidgetToolkitGradientStop> SortedStops = InFill.GradientStops;
				FillPainterSettingsUtils::SortGradientStops(SortedStops);

				GradientStops = MoveTemp(SortedStops);
			}

			if (!GradientMode.IsBound())
			{
				GradientMode = InFill.GradientMode;
			}

			if (!GradientEndpoint.IsBound())
			{
				GradientEndpoint = InFill.GradientEndpoint;
			}
		}
	};
}
