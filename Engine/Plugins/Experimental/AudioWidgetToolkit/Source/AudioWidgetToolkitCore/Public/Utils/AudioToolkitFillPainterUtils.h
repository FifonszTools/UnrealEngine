// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Layout/Geometry.h"
#include "Math/UnrealMathUtility.h"
#include "Rendering/DrawElements.h"
#include "Rendering/RenderingCommon.h"
#include "Rendering/SlateResourceHandle.h"
#include "Settings/AudioToolkitFillPainterSettings.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateBrush.h"
#include "Templates/SharedPointer.h"

class ISlateViewport;

namespace UE::Audio::WidgetToolkit
{
	// Tessellation and fill-mode helpers shared by the linear and arc fill painters.
	namespace FillPainterUtils
	{
		// Gradient stops of a paint pass; an empty view paints the solid color.
		using FGradientStopView = TConstArrayView<FAudioWidgetToolkitGradientStop>;

		// Angular size of one arc tessellation segment: fine enough that the strip reads as a smooth ring at typical knob sizes.
		constexpr float ArcSegmentAngle = 6.0f * UE_PI / 180.0f;

		// Procedural arc segments are coarser: each one costs a clip push and a viewport draw element.
		constexpr float ProceduralArcSegmentAngle = 10.0f * UE_PI / 180.0f;

		// A rectangle of a fill area, in its local space.
		struct FLocalRect
		{
			FVector2f Offset = FVector2f::ZeroVector;
			FVector2f Size = FVector2f::ZeroVector;
		};

		// Width of one pixel in local space, used to feather custom-vertex silhouettes.
		inline float ComputeFeather(const FGeometry& InGeometry)
		{
			return 1.0f / FMath::Max(InGeometry.Scale, UE_KINDA_SMALL_NUMBER);
		}

		// Plain white brush backing untextured custom-verts meshes and solid boxes.
		inline const FSlateBrush* GetWhiteBrush()
		{
			return FCoreStyle::Get().GetBrush("WhiteBrush");
		}

		// Whether the fill is a gradient with enough stops to form a ramp.
		inline bool HasMultiStopGradient(const FAudioToolkitFillPainterSettingsSlate& InFill)
		{
			return InFill.FillMode.Get() == EAudioWidgetToolkitFillMode::Gradient && InFill.GradientStops.Get().Num() > 1;
		}

		// Whether the fill is a brush with content to draw.
		inline bool HasPaintableBrush(const FAudioToolkitFillPainterSettingsSlate& InFill)
		{
			return InFill.FillMode.Get() == EAudioWidgetToolkitFillMode::Brush && (InFill.Brush.GetResourceObject() != nullptr || InFill.Brush.GetResourceName() != NAME_None);
		}

		// Whether the fill is procedural.
		inline bool HasProceduralModeEnabled(const FAudioToolkitFillPainterSettingsSlate& InFill, const TSharedPtr<const ISlateViewport>& InProceduralViewport)
		{
			return InFill.FillMode.Get() == EAudioWidgetToolkitFillMode::Procedural && InProceduralViewport.IsValid();
		}

		// Color of the solid fill.
		// A single gradient stop cannot form a gradient; use its color as the solid fill.
		inline FLinearColor GetSolidFillColor(const FAudioToolkitFillPainterSettingsSlate& InFill)
		{
			const TArray<FAudioWidgetToolkitGradientStop>& GradientStops = InFill.GradientStops.Get();
			const bool bSingleStopGradient = InFill.FillMode.Get() == EAudioWidgetToolkitFillMode::Gradient && GradientStops.Num() == 1;

			return bSingleStopGradient ? GradientStops[0].Color : InFill.Color.Get(FLinearColor::White);
		}

		// Draw effects for brush and procedural content: InDrawEffects, plus no gamma while the fill turns gamma correction off.
		inline ESlateDrawEffect GetImageDrawEffects(const FAudioToolkitFillPainterSettingsSlate& InFill, const ESlateDrawEffect InDrawEffects)
		{
			return InFill.bGammaCorrection ? InDrawEffects : InDrawEffects | ESlateDrawEffect::NoGamma;
		}

		// Triangle indices for a vertex grid laid out one major line at a time, InNumMinorLines vertices each.
		inline TArray<SlateIndex> BuildGridTriangleIndices(const int32 InNumMajorLines, const int32 InNumMinorLines)
		{
			TArray<SlateIndex> Indices;
			Indices.Reserve(6 * (InNumMajorLines - 1) * (InNumMinorLines - 1));

			for (int32 Major = 0; Major < InNumMajorLines - 1; ++Major)
			{
				for (int32 Minor = 0; Minor < InNumMinorLines - 1; ++Minor)
				{
					// Two triangles between this major line's vertex pair and the next line's.
					const int32 Near = Major * InNumMinorLines + Minor;
					const int32 Far  = Near + InNumMinorLines;

					Indices.Add(static_cast<SlateIndex>(Near));
					Indices.Add(static_cast<SlateIndex>(Near + 1));
					Indices.Add(static_cast<SlateIndex>(Far));
					Indices.Add(static_cast<SlateIndex>(Far));
					Indices.Add(static_cast<SlateIndex>(Near + 1));
					Indices.Add(static_cast<SlateIndex>(Far + 1));
				}
			}

			return Indices;
		}

		// Emits one non-instanced custom-verts draw.
		inline void DrawCustomVerts(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FSlateResourceHandle& InRenderingResource, const TArray<FSlateVertex>& InVertices, const TArray<SlateIndex>& InIndices, const ESlateDrawEffect InDrawEffects)
		{
			FSlateDrawElement::MakeCustomVerts(
				OutDrawElements,
				InLayerId,
				InRenderingResource,
				InVertices,
				InIndices,
				nullptr /*InInstanceData*/,
				0 /*InInstanceOffset*/,
				0 /*InNumInstances*/,
				InDrawEffects);
		}

		// The part of a fill area from InStart (0..1 along the travel, which starts at the bottom or the left) to the travel's end.
		inline FLocalRect ComputeTravelSpanFromStart(const FVector2f& InLocalSize, const EOrientation InFillOrientation, const float InStart)
		{
			const float Start = FMath::Clamp(InStart, 0.0f, 1.0f);

			if (InFillOrientation == Orient_Vertical)
			{
				return FLocalRect{
					.Offset = FVector2f::ZeroVector,
					.Size   = FVector2f(InLocalSize.X, InLocalSize.Y * (1.0f - Start)) };
			}

			return FLocalRect{
				.Offset = FVector2f(InLocalSize.X * Start, 0.0f),
				.Size   = FVector2f(InLocalSize.X * (1.0f - Start), InLocalSize.Y) };
		}
	}
}
