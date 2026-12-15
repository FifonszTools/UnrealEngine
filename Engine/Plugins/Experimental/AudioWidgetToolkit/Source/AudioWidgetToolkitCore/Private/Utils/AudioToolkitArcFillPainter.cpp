// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Utils/AudioToolkitArcFillPainter.h"

#include "Layout/Clipping.h"
#include "Layout/Geometry.h"
#include "Math/UnrealMathUtility.h"
#include "Rendering/DrawElements.h"
#include "Rendering/RenderingCommon.h"
#include "Rendering/SlateRenderTransform.h"
#include "Rendering/SlateResourceHandle.h"
#include "Styling/SlateBrush.h"
#include "Textures/SlateShaderResource.h"
#include "Utils/AudioToolkitFillPainterUtils.h"

namespace UE::Audio::WidgetToolkit
{
	namespace AudioToolkitArcFillPainterPrivate
	{
		using namespace FillPainterUtils;

		// Bounding square of the arc's outer circle; anchors brush UVs and procedural content.
		struct FArcBoundingSquare
		{
			FVector2f Origin = FVector2f::ZeroVector;
			FVector2f Size   = FVector2f::ZeroVector;
		};

		// One tessellation row of the arc strip.
		struct FArcVertexRow
		{
			float Radius = 0.0f;
			float Alpha  = 0.0f;
		};

		using FArcVertexRowArray = TArray<FArcVertexRow, TInlineAllocator<4>>;
		using FArcRowColorArray  = TArray<FLinearColor, TInlineAllocator<4>>;

		// Radial gradient ramp of the ring, resolved once per paint; empty stops mean the ring has no radial gradient.
		// Stops view the same storage as FArcResolvedFill::GradientStops.
		struct FArcRadialRamp
		{
			FGradientStopView Stops;
			float Thickness = UE_KINDA_SMALL_NUMBER;

			bool IsActive() const
			{
				return !Stops.IsEmpty();
			}
		};

		// Fill style resolved once per paint pass: every attribute getter runs a single time, so the stops view stays valid for the whole pass.
		struct FArcResolvedFill
		{
			// Views the GradientStops attribute's storage; ResolveArcFill performs the pass's last read of that attribute.
			FGradientStopView GradientStops;
			FLinearColor SolidFillColor = FLinearColor::White;
			FLinearColor BrushTint = FLinearColor::White;
			EAudioWidgetToolkitGradientMode GradientMode = EAudioWidgetToolkitGradientMode::Auto;
			float GradientEndpoint = 1.0f;
			bool bBrushValid = false;
			bool bMultiStopGradient = false;
		};

		// Direction of an arc angle (radians from 12 o'clock, clockwise positive) in slate local space (y down).
		FVector2f ArcAngleToDirection(const float InAngleRadians)
		{
			return FVector2f(FMath::Sin(InAngleRadians), -FMath::Cos(InAngleRadians));
		}

		// Segments of the filled sweep at the given tessellation angle, at least one.
		int32 ComputeArcSegmentCount(const float InFilledSweep, const float InSegmentAngle)
		{
			return FMath::Max(1, FMath::CeilToInt(InFilledSweep / InSegmentAngle));
		}

		// Reads each fill attribute once for the paint pass; the stops read happens after the helpers that re-execute its getter,
		// so the returned view stays valid for the rest of the pass.
		FArcResolvedFill ResolveArcFill(const FAudioToolkitFillPainterSettingsSlate& InFill)
		{
			const bool bBrushValid = HasPaintableBrush(InFill);
			const bool bMultiStopGradient = HasMultiStopGradient(InFill);
			const FLinearColor SolidFillColor = GetSolidFillColor(InFill);

			// The brush's authored tint reaches the draw only when baked into the vertex colors.
			const FLinearColor BrushTint = bBrushValid ? InFill.Brush.TintColor.GetSpecifiedColor() : FLinearColor::White;

			return FArcResolvedFill{
				.GradientStops      = InFill.GradientStops.Get(),
				.SolidFillColor     = SolidFillColor,
				.BrushTint          = BrushTint,
				.GradientMode       = InFill.GradientMode.Get(),
				.GradientEndpoint   = InFill.GradientEndpoint.Get(),
				.bBrushValid        = bBrushValid,
				.bMultiStopGradient = bMultiStopGradient };
		}

		// Over the unrolled arc, the Vertical and Radial gradient modes both run radially: 0 at the inner edge, 1 at the outer.
		// Radial honors GradientEndpoint, ending the ramp that fraction into the ring thickness; Vertical spans the full thickness.
		FArcRadialRamp ResolveArcRadialRamp(const FArcResolvedFill& InFill, const FAudioToolkitArcFillPaintParams& InParams)
		{
			const EAudioWidgetToolkitGradientMode GradientMode = InFill.GradientMode;
			const bool bRadialGradient = InFill.bMultiStopGradient && (GradientMode == EAudioWidgetToolkitGradientMode::Vertical || GradientMode == EAudioWidgetToolkitGradientMode::Radial);

			if (!bRadialGradient)
			{
				return FArcRadialRamp();
			}

			const float RadialGradientEndpoint = GradientMode == EAudioWidgetToolkitGradientMode::Radial ? InFill.GradientEndpoint : 1.0f;

			return FArcRadialRamp{
				.Stops     = InFill.GradientStops,
				.Thickness = FMath::Max(RadialGradientEndpoint * (InParams.OuterRadius - InParams.InnerRadius), UE_KINDA_SMALL_NUMBER) };
		}

		// Square centered on the arc's center, spanning the outer circle's diameter.
		FArcBoundingSquare ComputeArcBoundingSquare(const FAudioToolkitArcFillPaintParams& InParams)
		{
			return FArcBoundingSquare{
				.Origin = FVector2f(InParams.Center) - FVector2f(InParams.OuterRadius, InParams.OuterRadius),
				.Size   = FVector2f(InParams.OuterRadius * 2.0f, InParams.OuterRadius * 2.0f) };
		}

		// Rows of the arc strip, outer edge inward, feather rows fading the silhouette.
		FArcVertexRowArray BuildArcVertexRows(const FAudioToolkitArcFillPaintParams& InParams, const FArcRadialRamp& InRadialRamp, const float InFeather)
		{
			FArcVertexRowArray Rows;
			Rows.Add({ InParams.OuterRadius + InFeather, 0.0f });
			Rows.Add({ InParams.OuterRadius, 1.0f });

			// A radial gradient gets a row per interior stop, so the color ramp stays exact between rows.
			for (int32 Index = InRadialRamp.Stops.Num() - 1; Index >= 0; --Index)
			{
				const float StopRadius = InParams.InnerRadius + InRadialRamp.Stops[Index].Position * InRadialRamp.Thickness;

				if (StopRadius > InParams.InnerRadius && StopRadius < InParams.OuterRadius)
				{
					Rows.Add({ StopRadius, 1.0f });
				}
			}

			Rows.Add({ InParams.InnerRadius, 1.0f });

			// A disc (or a ring thinner than the feather) has no inner edge to fade.
			if (InParams.InnerRadius > InFeather)
			{
				Rows.Add({ InParams.InnerRadius - InFeather, 0.0f });
			}

			return Rows;
		}

		// Radial gradient color of each arc strip row; empty without a radial gradient.
		FArcRowColorArray BuildArcRadialRowColors(const FArcVertexRowArray& InRows, const FArcRadialRamp& InRadialRamp, const float InInnerRadius)
		{
			FArcRowColorArray RadialRowColors;

			if (!InRadialRamp.IsActive())
			{
				return RadialRowColors;
			}

			RadialRowColors.Reserve(InRows.Num());

			for (const FArcVertexRow& Row : InRows)
			{
				RadialRowColors.Add(FillPainterSettingsUtils::SampleGradientStops(InRadialRamp.Stops, (Row.Radius - InInnerRadius) / InRadialRamp.Thickness));
			}

			return RadialRowColors;
		}

		// Vertices of the arc strip: one row stack per angular boundary; the extra first and last boundaries are alpha-zero end caps.
		// Custom-vertex geometry gets no MSAA, so every edge is feathered instead.
		// An extra one-pixel row (radial edges) and boundary (angular end caps) of alpha-zero vertices fades the coverage out.
		// The feather sits outside the nominal edges, so the ring reads at its authored size.
		TArray<FSlateVertex> BuildArcStripVertices(const FGeometry& InArcAreaGeometry, const FArcResolvedFill& InFill, const FAudioToolkitArcFillPaintParams& InParams, const float InFilledSweep, const int32 InNumSegments, const FArcVertexRowArray& InRows, const FArcRowColorArray& InRadialRowColors, const FSlateShaderResourceProxy* const InBrushResourceProxy)
		{
			// Row colors are only built for a radial gradient; any other multi-stop gradient runs along the sweep.
			const bool bRadialGradient = !InRadialRowColors.IsEmpty();
			const bool bSweepGradient  = InFill.bMultiStopGradient && !bRadialGradient;

			const FSlateRenderTransform& RenderTransform = InArcAreaGeometry.GetAccumulatedRenderTransform();

			// Brush UVs are anchored to the bounding square of the arc's outer circle.
			const FArcBoundingSquare UVSquare = ComputeArcBoundingSquare(InParams);
			const float UVScale = 1.0f / static_cast<float>(UVSquare.Size.X);

			// An atlased brush occupies a sub-rect of a shared texture page; custom verts get no batcher UV remap, so bake it into the vertices.
			const FVector2f AtlasUVStart = InBrushResourceProxy != nullptr ? InBrushResourceProxy->StartUV : FVector2f(0.0f, 0.0f);
			const FVector2f AtlasUVSize  = InBrushResourceProxy != nullptr ? InBrushResourceProxy->SizeUV  : FVector2f(1.0f, 1.0f);

			const float Feather      = ComputeFeather(InArcAreaGeometry);
			const float MidRadius    = FMath::Max((InParams.InnerRadius + InParams.OuterRadius) * 0.5f, 1.0f);
			const float FeatherAngle = Feather / MidRadius;

			const int32 NumRows = InRows.Num();

			TArray<FSlateVertex> Vertices;
			Vertices.Reserve(NumRows * (InNumSegments + 3));

			for (int32 Boundary = -1; Boundary <= InNumSegments + 1; ++Boundary)
			{
				const bool bEndCap = Boundary < 0 || Boundary > InNumSegments;

				const int32 ClampedBoundary = FMath::Clamp(Boundary, 0, InNumSegments);
				const float SweepFromStart = InFilledSweep * ClampedBoundary / InNumSegments;
				const float CapOffset = Boundary < 0 ? -FeatherAngle : (Boundary > InNumSegments ? FeatherAngle : 0.0f);
				const FVector2f Direction = ArcAngleToDirection(InParams.ArcStartAngle + SweepFromStart + CapOffset);

				// Sweep gradient stops are anchored to the full sweep, so the sample fraction ignores the fill reveal.
				const FLinearColor BoundaryColor = bSweepGradient ? FillPainterSettingsUtils::SampleGradientStops(InFill.GradientStops, SweepFromStart / InParams.ArcSweepAngle) : InFill.SolidFillColor;

				for (int32 RowIndex = 0; RowIndex < NumRows; ++RowIndex)
				{
					const FArcVertexRow& Row = InRows[RowIndex];

					FLinearColor VertexLinearColor = InParams.WidgetStyleTint * (InFill.bBrushValid ? InFill.BrushTint : (bRadialGradient ? InRadialRowColors[RowIndex] : BoundaryColor));
					VertexLinearColor.A *= bEndCap ? 0.0f : Row.Alpha;

					const FVector2f Position = FVector2f(InParams.Center) + Direction * Row.Radius;

					Vertices.Add(FSlateVertex::Make(RenderTransform, Position, AtlasUVStart + ((Position - UVSquare.Origin) * UVScale) * AtlasUVSize, VertexLinearColor.ToFColor(true /*bSRGB*/)));
				}
			}

			return Vertices;
		}

		// Draws the procedural arc fill: the viewport is anchored to the arc's bounding square and revealed one ring wedge at a time.
		// A Slate clip zone is a quad, so the arc is approximated by clipped viewport draws.
		int32 PaintProceduralArcFill(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InArcAreaGeometry, const FAudioToolkitFillPainterSettingsSlate& InFill, const FAudioToolkitArcFillPaintParams& InParams, const float InFilledSweep)
		{
			const ESlateDrawEffect ViewportDrawEffects = GetImageDrawEffects(InFill, InParams.DrawEffects);

			const int32 NumSegments  = ComputeArcSegmentCount(InFilledSweep, ProceduralArcSegmentAngle);
			const float SegmentSweep = InFilledSweep / NumSegments;

			// The quad's outer corners circumscribe the arc so the ring's bulge between corners survives the clip.
			// The quad also admits a sliver inside the inner edge, left for the widget's inner content to cover.
			const float OuterClipRadius = InParams.OuterRadius / FMath::Cos(SegmentSweep * 0.5f);

			const FArcBoundingSquare BoundingSquare = ComputeArcBoundingSquare(InParams);
			const FPaintGeometry BoxGeometry = InArcAreaGeometry.ToPaintGeometry(BoundingSquare.Size, FSlateLayoutTransform(BoundingSquare.Origin));

			const FSlateRenderTransform& RenderTransform = InArcAreaGeometry.GetAccumulatedRenderTransform();

			for (int32 Segment = 0; Segment < NumSegments; ++Segment)
			{
				const FVector2f StartDirection = ArcAngleToDirection(InParams.ArcStartAngle + SegmentSweep * Segment);
				const FVector2f EndDirection   = ArcAngleToDirection(InParams.ArcStartAngle + SegmentSweep * (Segment + 1));
				const FVector2f Center(InParams.Center);

				OutDrawElements.PushClip(FSlateClippingZone(
					TransformPoint(RenderTransform, Center + StartDirection * OuterClipRadius),
					TransformPoint(RenderTransform, Center + EndDirection * OuterClipRadius),
					TransformPoint(RenderTransform, Center + StartDirection * InParams.InnerRadius),
					TransformPoint(RenderTransform, Center + EndDirection * InParams.InnerRadius)));

				FSlateDrawElement::MakeViewport(OutDrawElements, InLayerId, BoxGeometry, InParams.ProceduralViewport, ViewportDrawEffects, InParams.WidgetStyleTint);

				OutDrawElements.PopClip();
			}

			return InLayerId;
		}

		// Draws the solid/gradient/brush arc fill, tessellated into an annular custom-vertex strip with feathered edges.
		int32 PaintTessellatedArcFill(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InArcAreaGeometry, const FAudioToolkitFillPainterSettingsSlate& InFill, const FAudioToolkitArcFillPaintParams& InParams, const float InFilledSweep)
		{
			const FArcResolvedFill ResolvedFill = ResolveArcFill(InFill);

			const FArcRadialRamp RadialRamp = ResolveArcRadialRamp(ResolvedFill, InParams);
			const FArcVertexRowArray Rows  = BuildArcVertexRows(InParams, RadialRamp, ComputeFeather(InArcAreaGeometry));

			// A radial gradient's colors are constant per row; a sweep gradient's are constant per boundary.
			const FArcRowColorArray RadialRowColors = BuildArcRadialRowColors(Rows, RadialRamp, InParams.InnerRadius);

			const int32 NumSegments = ComputeArcSegmentCount(InFilledSweep, ArcSegmentAngle);

			const FSlateBrush* const Brush = ResolvedFill.bBrushValid ? &InFill.Brush : GetWhiteBrush();

			// The sized overload so a material brush's proxy resource matches the arc's bounding square.
			const FVector2f BrushLocalSize = ComputeArcBoundingSquare(InParams).Size;
			const FSlateResourceHandle& RenderingResource = Brush->GetRenderingResource(BrushLocalSize, InArcAreaGeometry.Scale);

			const TArray<FSlateVertex> Vertices = BuildArcStripVertices(InArcAreaGeometry, ResolvedFill, InParams, InFilledSweep, NumSegments, Rows, RadialRowColors, RenderingResource.GetResourceProxy());

			// Boundaries -1 and NumSegments + 1 are the alpha-zero angular end caps.
			const TArray<SlateIndex> Indices = BuildGridTriangleIndices(NumSegments + 3, Rows.Num());

			const ESlateDrawEffect DrawEffects = ResolvedFill.bBrushValid ? GetImageDrawEffects(InFill, InParams.DrawEffects) : InParams.DrawEffects;

			DrawCustomVerts(OutDrawElements, InLayerId, RenderingResource, Vertices, Indices, DrawEffects);

			return InLayerId;
		}
	}

	int32 ArcFillPainter::PaintArcFill(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InArcAreaGeometry, const FAudioToolkitFillPainterSettingsSlate& InFill, const FAudioToolkitArcFillPaintParams& InParams)
	{
		using namespace AudioToolkitArcFillPainterPrivate;

		ensureMsgf(InParams.ArcSweepAngle >= 0.0f, TEXT("PaintArcFill: ArcSweepAngle must be non-negative (got %f); counter-clockwise sweeps are unsupported."), InParams.ArcSweepAngle);

		const float FillAmount  = FMath::Clamp(InParams.FillAmount, 0.0f, 1.0f);
		const float FilledSweep = InParams.ArcSweepAngle * FillAmount;

		if (!InFill.bShowFill.Get() || FilledSweep <= 0.0f || InParams.OuterRadius <= InParams.InnerRadius)
		{
			return InLayerId;
		}

		if (HasProceduralModeEnabled(InFill, InParams.ProceduralViewport))
		{
			return PaintProceduralArcFill(OutDrawElements, InLayerId, InArcAreaGeometry, InFill, InParams, FilledSweep);
		}

		return PaintTessellatedArcFill(OutDrawElements, InLayerId, InArcAreaGeometry, InFill, InParams, FilledSweep);
	}
}
