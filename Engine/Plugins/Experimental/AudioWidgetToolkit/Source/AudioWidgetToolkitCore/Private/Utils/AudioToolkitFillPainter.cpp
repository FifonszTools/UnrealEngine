// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Utils/AudioToolkitFillPainter.h"

#include "Layout/Clipping.h"
#include "Layout/Geometry.h"
#include "Math/UnrealMathUtility.h"
#include "Rendering/DrawElements.h"
#include "Rendering/RenderingCommon.h"
#include "Rendering/SlateRenderTransform.h"
#include "Rendering/SlateResourceHandle.h"
#include "Styling/SlateBrush.h"
#include "Templates/Function.h"
#include "Utils/AudioToolkitFillPainterUtils.h"

namespace UE::Audio::WidgetToolkit
{
	namespace AudioToolkitFillPainterPrivate
	{
		using namespace FillPainterUtils;

		// Travel-axis frame of a rounded fill: sizes along and across the reveal direction, radius clamped to the strip.
		struct FRoundedFillFrame
		{
			FVector2f LocalSize = FVector2f::ZeroVector;
			EOrientation TravelOrientation = Orient_Vertical;
			float TravelLength = 0.0f;
			float CrossSize    = 0.0f;
			float FilledLength = 0.0f;
			float CornerRadius = 0.0f;

			bool IsEmpty() const
			{
				return FilledLength <= 0.0f || CrossSize <= 0.0f;
			}

			bool IsVerticalTravel() const
			{
				return TravelOrientation == Orient_Vertical;
			}
		};

		// Center-anchored frame of a radial fill: half sizes, radius clamped to fit, and the gradient ramp radius.
		struct FRadialFillFrame
		{
			FVector2f LocalSize  = FVector2f::ZeroVector;
			float HalfSizeX      = 0.0f;
			float HalfSizeY      = 0.0f;
			float CornerRadius   = 0.0f;
			float GradientRadius = UE_KINDA_SMALL_NUMBER;

			bool IsEmpty() const
			{
				return HalfSizeX <= 0.0f || HalfSizeY <= 0.0f;
			}
		};

		// Silhouette exit of one polar-mesh ray.
		struct FRayBoundary
		{
			float Distance = 0.0f;
			bool bCurved   = false;
		};

		// A gradient is a stack of constant-color bands; the band axis is perpendicular to the fill axis.
		EOrientation GetGradientBandAxis(const EOrientation InFillOrientation)
		{
			return InFillOrientation == Orient_Vertical ? Orient_Horizontal : Orient_Vertical;
		}

		// UV scale anchoring 0..1 UVs to the full local area.
		FVector2f ComputeFullAreaUVScale(const FVector2f& InLocalSize)
		{
			return FVector2f(1.0f / FMath::Max(InLocalSize.X, 1.0f), 1.0f / FMath::Max(InLocalSize.Y, 1.0f));
		}

		// Paint geometry of the filled portion: the fill area cropped to InFillAmount from travel start (bottom / left).
		FPaintGeometry ComputeFillGeometry(const FGeometry& InFillAreaGeometry, const EOrientation InFillOrientation, const float InFillAmount)
		{
			const FVector2f LocalSize = InFillAreaGeometry.GetLocalSize();

			FVector2f FillSize   = LocalSize;
			FVector2f FillOffset = FVector2f::ZeroVector;

			if (InFillOrientation == Orient_Vertical)
			{
				FillSize.Y   = LocalSize.Y * InFillAmount;
				FillOffset.Y = LocalSize.Y - FillSize.Y;
			}
			else
			{
				FillSize.X = LocalSize.X * InFillAmount;
			}

			return InFillAreaGeometry.ToPaintGeometry(FillSize, FSlateLayoutTransform(FillOffset));
		}

		// Emits one content draw revealed by clipping to the filled portion.
		void DrawClippedToFill(FSlateWindowElementList& OutDrawElements, const FPaintGeometry& InFillGeometry, const TFunctionRef<void()> InDrawContent)
		{
			OutDrawElements.PushClip(FSlateClippingZone(InFillGeometry));

			InDrawContent();

			OutDrawElements.PopClip();
		}

		// Cross-axis inset of a rounded rect's silhouette at a travel position: nonzero only inside the two caps.
		float ComputeRoundedFillCrossInset(const float InTravel, const float InCornerRadius, const float InTravelLength)
		{
			const float CapDistance = FMath::Max3(InCornerRadius - InTravel, InTravel - (InTravelLength - InCornerRadius), 0.0f);

			return InCornerRadius - FMath::Sqrt(FMath::Max(InCornerRadius * InCornerRadius - CapDistance * CapDistance, 0.0f));
		}

		// Cap depth at an angular boundary: 0 at the cap's flat end, InCornerRadius where the cap meets the straight section.
		// Equal-angle boundaries put the subdivisions where the silhouette changes fastest.
		float ComputeCapDepth(const float InCornerRadius, const int32 InBoundary, const int32 InNumBoundaries)
		{
			return InCornerRadius * (1.0f - FMath::Cos(UE_HALF_PI * InBoundary / InNumBoundaries));
		}

		// Subdivisions of a quarter-circle cap at the given segment angle.
		int32 ComputeNumCapSegments(const float InSegmentAngle)
		{
			return FMath::CeilToInt(UE_HALF_PI / InSegmentAngle);
		}

		// Frame of a rounded fill whose travel runs along the given orientation.
		FRoundedFillFrame ComputeRoundedFillFrame(const FGeometry& InFillAreaGeometry, const EOrientation InFillOrientation, const float InFillAmount, const float InCornerRadius)
		{
			const bool bVertical      = InFillOrientation == Orient_Vertical;
			const FVector2f LocalSize = InFillAreaGeometry.GetLocalSize();
			const float TravelLength  = static_cast<float>(bVertical ? LocalSize.Y : LocalSize.X);
			const float CrossSize     = static_cast<float>(bVertical ? LocalSize.X : LocalSize.Y);

			return FRoundedFillFrame{
				.LocalSize         = LocalSize,
				.TravelOrientation = InFillOrientation,
				.TravelLength      = TravelLength,
				.CrossSize         = CrossSize,
				.FilledLength      = TravelLength * InFillAmount,
				.CornerRadius      = FMath::Min3(InCornerRadius, CrossSize * 0.5f, TravelLength * 0.5f) };
		}

		// Stop fractions ascending; a ring per stop keeps the color ramp exact between rings.
		TArray<float, TInlineAllocator<8>> BuildSortedStopFractions(const TArray<FAudioWidgetToolkitGradientStop>& InStops)
		{
			TArray<float, TInlineAllocator<8>> StopFractions;
			StopFractions.Reserve(InStops.Num());

			for (const FAudioWidgetToolkitGradientStop& Stop : InStops)
			{
				StopFractions.Add(Stop.Position);
			}

			StopFractions.Sort();

			return StopFractions;
		}

		// Frame of a radial fill anchored to the fill area's center.
		FRadialFillFrame ComputeRadialFillFrame(const FGeometry& InFillAreaGeometry, const float InCornerRadius, const float InGradientEndpoint)
		{
			const FVector2f LocalSize = InFillAreaGeometry.GetLocalSize();
			const float HalfSizeX     = static_cast<float>(LocalSize.X) * 0.5f;
			const float HalfSizeY     = static_cast<float>(LocalSize.Y) * 0.5f;

			return FRadialFillFrame{
				.LocalSize    = LocalSize,
				.HalfSizeX    = HalfSizeX,
				.HalfSizeY    = HalfSizeY,
				.CornerRadius = FMath::Min3(InCornerRadius, HalfSizeX, HalfSizeY),
				// Radius where the last stop lands; a zero endpoint collapses the ramp to a subpixel dot, leaving the last color everywhere.
				.GradientRadius = FMath::Max(InGradientEndpoint * FMath::Max(HalfSizeX, HalfSizeY), UE_KINDA_SMALL_NUMBER) };
		}

		// Adds a ray angle wrapped into [0, 2 pi).
		void AppendWrappedRayAngle(TArray<float>& OutRayAngles, const float InRayAngle)
		{
			OutRayAngles.Add(InRayAngle < 0.0f ? InRayAngle + UE_TWO_PI : InRayAngle);
		}

		// Rays through the points where a stop circle crosses a straight edge keep the color contours exact where they meet the silhouette.
		// Between uniform rays a clamped stop ring otherwise snaps onto the edge visibly early.
		void AppendEdgeCrossingRays(TArray<float>& OutRayAngles, const float InStopRadius, const float InEdgeOffset, const float InEdgeHalfLength, const EOrientation InEdgeOrientation, const float InCornerRadius)
		{
			if (InStopRadius <= InEdgeOffset)
			{
				return;
			}

			const float CrossOffset = FMath::Sqrt(InStopRadius * InStopRadius - InEdgeOffset * InEdgeOffset);

			// Crossings on the corner arcs are already covered by the corner rays.
			if (CrossOffset > InEdgeHalfLength - InCornerRadius)
			{
				return;
			}

			for (const float SignEdge : { -1.0f, 1.0f })
			{
				for (const float SignCross : { -1.0f, 1.0f })
				{
					const float RayAngle = InEdgeOrientation == Orient_Vertical
						? FMath::Atan2(SignCross * CrossOffset, SignEdge * InEdgeOffset)
						: FMath::Atan2(SignEdge * InEdgeOffset, SignCross * CrossOffset);

					AppendWrappedRayAngle(OutRayAngles, RayAngle);
				}
			}
		}

		// Ray angles of the polar mesh, ascending with coincident rays dropped.
		// Uniform rays under-sample a corner arc that is small and far from the center, collapsing its curve to a point.
		// A ray through every corner-arc subdivision point (or through a sharp corner itself) keeps the silhouette exact regardless of the aspect ratio.
		TArray<float> BuildRadialFillRayAngles(const FRadialFillFrame& InFrame, const TArray<float, TInlineAllocator<8>>& InStopFractions)
		{
			const int32 NumUniformRays = FMath::CeilToInt(UE_TWO_PI / ArcSegmentAngle);
			const int32 NumCapSegments = ComputeNumCapSegments(ArcSegmentAngle);

			TArray<float> RayAngles;
			RayAngles.Reserve(NumUniformRays + 4 * (NumCapSegments + 1) + 8 * InStopFractions.Num());

			for (int32 Ray = 0; Ray < NumUniformRays; ++Ray)
			{
				RayAngles.Add(UE_TWO_PI * Ray / NumUniformRays);
			}

			// A zero radius collapses each corner arc to the sharp corner point, which still needs its exact ray.
			const int32 NumCornerSegments = InFrame.CornerRadius > 0.0f ? NumCapSegments : 0;

			for (const float SignX : { -1.0f, 1.0f })
			{
				for (const float SignY : { -1.0f, 1.0f })
				{
					const FVector2f CornerCenter(SignX * (InFrame.HalfSizeX - InFrame.CornerRadius), SignY * (InFrame.HalfSizeY - InFrame.CornerRadius));

					for (int32 Segment = 0; Segment <= NumCornerSegments; ++Segment)
					{
						const float ArcAngle = UE_HALF_PI * Segment / NumCapSegments;
						const FVector2f ArcPoint = CornerCenter + FVector2f(SignX * FMath::Cos(ArcAngle), SignY * FMath::Sin(ArcAngle)) * InFrame.CornerRadius;

						const float RayAngle = static_cast<float>(FMath::Atan2(ArcPoint.Y, ArcPoint.X));

						AppendWrappedRayAngle(RayAngles, RayAngle);
					}
				}
			}

			for (const float StopFraction : InStopFractions)
			{
				// Left/right edges, then top/bottom.
				AppendEdgeCrossingRays(RayAngles, StopFraction * InFrame.GradientRadius, InFrame.HalfSizeX, InFrame.HalfSizeY, Orient_Vertical, InFrame.CornerRadius);
				AppendEdgeCrossingRays(RayAngles, StopFraction * InFrame.GradientRadius, InFrame.HalfSizeY, InFrame.HalfSizeX, Orient_Horizontal, InFrame.CornerRadius);
			}

			RayAngles.Sort();

			// Coincident rays only add degenerate quads; drop them.
			for (int32 Index = RayAngles.Num() - 1; Index > 0; --Index)
			{
				if (RayAngles[Index] - RayAngles[Index - 1] < UE_KINDA_SMALL_NUMBER)
				{
					RayAngles.RemoveAt(Index);
				}
			}

			return RayAngles;
		}

		// The ray exits through the nearest axis edge, or through the corner circle when that exit lands inside a corner region.
		FRayBoundary ComputeRayBoundary(const FVector2f& InDirection, const FRadialFillFrame& InFrame)
		{
			const float EdgeDistanceX = FMath::Abs(InDirection.X) > UE_KINDA_SMALL_NUMBER ? InFrame.HalfSizeX / static_cast<float>(FMath::Abs(InDirection.X)) : UE_MAX_FLT;
			const float EdgeDistanceY = FMath::Abs(InDirection.Y) > UE_KINDA_SMALL_NUMBER ? InFrame.HalfSizeY / static_cast<float>(FMath::Abs(InDirection.Y)) : UE_MAX_FLT;

			FRayBoundary Boundary;
			Boundary.Distance = FMath::Min(EdgeDistanceX, EdgeDistanceY);

			const FVector2f EdgeExit = InDirection * Boundary.Distance;

			if (InFrame.CornerRadius > 0.0f && FMath::Abs(EdgeExit.X) > InFrame.HalfSizeX - InFrame.CornerRadius && FMath::Abs(EdgeExit.Y) > InFrame.HalfSizeY - InFrame.CornerRadius)
			{
				const FVector2f CornerCenter(FMath::Sign(EdgeExit.X) * (InFrame.HalfSizeX - InFrame.CornerRadius), FMath::Sign(EdgeExit.Y) * (InFrame.HalfSizeY - InFrame.CornerRadius));

				// Far root of the unit-direction ray vs corner circle quadratic: the ray leaves the silhouette through the arc.
				const float HalfB = static_cast<float>(FVector2f::DotProduct(InDirection, CornerCenter));
				const float Discriminant = HalfB * HalfB - static_cast<float>(CornerCenter.SizeSquared()) + InFrame.CornerRadius * InFrame.CornerRadius;

				if (Discriminant >= 0.0f)
				{
					Boundary.Distance = HalfB + FMath::Sqrt(Discriminant);
					Boundary.bCurved = true;
				}
			}

			return Boundary;
		}

		// Vertices of the polar mesh: one ring stack per ray, the final ray repeating the first to close the loop on identical seam vertices.
		// Custom-vertex geometry gets no MSAA, so corner-arc boundary vertices fade a one-pixel inward feather to alpha zero at the silhouette.
		// The axis-aligned edges stay hard; feathering them reads as blur.
		TArray<FSlateVertex> BuildRadialFillVertices(const FGeometry& InFillAreaGeometry, const FRadialFillFrame& InFrame, const TArray<FAudioWidgetToolkitGradientStop>& InGradientStops, const TArray<float, TInlineAllocator<8>>& InStopFractions, const TArray<float>& InRayAngles, const int32 InNumRings, const FLinearColor& InTint)
		{
			const FVector2f Center(InFrame.HalfSizeX, InFrame.HalfSizeY);

			const float Feather = ComputeFeather(InFillAreaGeometry);
			const FSlateRenderTransform& RenderTransform = InFillAreaGeometry.GetAccumulatedRenderTransform();
			const FVector2f UVScale = ComputeFullAreaUVScale(InFrame.LocalSize);

			const int32 NumRays = InRayAngles.Num();

			TArray<FSlateVertex> Vertices;
			Vertices.Reserve((NumRays + 1) * InNumRings);

			for (int32 Ray = 0; Ray <= NumRays; ++Ray)
			{
				// The final boundary repeats the first ray to close the seam.
				const float Angle = InRayAngles[Ray < NumRays ? Ray : 0];
				const FVector2f Direction(FMath::Cos(Angle), FMath::Sin(Angle));

				const FRayBoundary Boundary = ComputeRayBoundary(Direction, InFrame);
				const float SideFeather = Boundary.bCurved ? FMath::Min(Feather, Boundary.Distance) : 0.0f;

				// Ring distances along the ray, stop rings clamped into the silhouette.
				TArray<float, TInlineAllocator<12>> RingDistances;
				RingDistances.Add(0.0f);

				for (const float StopFraction : InStopFractions)
				{
					RingDistances.Add(FMath::Clamp(StopFraction * InFrame.GradientRadius, 0.0f, Boundary.Distance - SideFeather));
				}

				RingDistances.Add(Boundary.Distance - SideFeather);
				RingDistances.Add(Boundary.Distance);

				for (int32 Ring = 0; Ring < InNumRings; ++Ring)
				{
					const float RingDistance = RingDistances[Ring];
					const bool bBoundaryRing = Ring == InNumRings - 1;

					FLinearColor VertexLinearColor = InTint * FillPainterSettingsUtils::SampleGradientStops(InGradientStops, RingDistance / InFrame.GradientRadius);
					VertexLinearColor.A *= bBoundaryRing && Boundary.bCurved ? 0.0f : 1.0f;

					const FVector2f Position = Center + Direction * RingDistance;

					Vertices.Add(FSlateVertex::Make(RenderTransform, Position, Position * UVScale, VertexLinearColor.ToFColor(true /*bSRGB*/)));
				}
			}

			return Vertices;
		}

		// Draws a radial gradient fill as a polar mesh anchored to the fill area's center and bounded by its rounded silhouette.
		// The gradient is circular: stops run from the center to InGradientEndpoint's fraction of the farthest-edge distance, and the last color continues beyond.
		int32 PaintRadialFill(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InFillAreaGeometry, const float InCornerRadius, const float InGradientEndpoint, const TArray<FAudioWidgetToolkitGradientStop>& InGradientStops, const FLinearColor& InTint, const ESlateDrawEffect InDrawEffects)
		{
			const FRadialFillFrame Frame = ComputeRadialFillFrame(InFillAreaGeometry, InCornerRadius, InGradientEndpoint);

			if (Frame.IsEmpty())
			{
				return InLayerId;
			}

			const TArray<float, TInlineAllocator<8>> StopFractions = BuildSortedStopFractions(InGradientStops);
			const TArray<float> RayAngles = BuildRadialFillRayAngles(Frame, StopFractions);

			// Rings run center outward: the center point, one per gradient stop, the inward feather ring, and the boundary ring.
			const int32 NumRings = StopFractions.Num() + 3;

			const TArray<FSlateVertex> Vertices = BuildRadialFillVertices(InFillAreaGeometry, Frame, InGradientStops, StopFractions, RayAngles, NumRings, InTint);
			const TArray<SlateIndex> Indices    = BuildGridTriangleIndices(RayAngles.Num() + 1, NumRings);

			DrawCustomVerts(OutDrawElements, InLayerId, GetWhiteBrush()->GetRenderingResource(), Vertices, Indices, InDrawEffects);

			return InLayerId;
		}

		// Reveals full-area-anchored fill content (a procedural viewport) through the rounded fill silhouette.
		// A Slate clip zone is a quad, so the cap regions are approximated by a stack of thin clipped draws.
		// Each strip uses its narrower end's inset, so it never pokes outside the silhouette.
		// InDrawContent emits the content draw once per strip.
		int32 PaintRoundedClippedFill(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InFillAreaGeometry, const EOrientation InFillOrientation, const float InFillAmount, const float InCornerRadius, const TFunctionRef<void()> InDrawContent)
		{
			const FRoundedFillFrame Frame = ComputeRoundedFillFrame(InFillAreaGeometry, InFillOrientation, InFillAmount, InCornerRadius);

			if (Frame.IsEmpty())
			{
				return InLayerId;
			}

			// One clipped content draw revealing the travel band, inset on both cross-axis sides.
			const auto DrawClippedBand = [&OutDrawElements, &InFillAreaGeometry, &InDrawContent, &Frame](const float InTravelStart, const float InTravelEnd, const float InCrossInset)
			{
				const float TravelStart = FMath::Clamp(InTravelStart, 0.0f, Frame.FilledLength);
				const float TravelEnd   = FMath::Clamp(InTravelEnd, 0.0f, Frame.FilledLength);

				if (TravelEnd <= TravelStart)
				{
					return;
				}

				const FVector2f BandSize = Frame.IsVerticalTravel()
					? FVector2f(Frame.CrossSize - 2.0f * InCrossInset, TravelEnd - TravelStart)
					: FVector2f(TravelEnd - TravelStart, Frame.CrossSize - 2.0f * InCrossInset);

				const FVector2f BandOffset = Frame.IsVerticalTravel()
					? FVector2f(InCrossInset, Frame.LocalSize.Y - TravelEnd)
					: FVector2f(TravelStart, InCrossInset);

				OutDrawElements.PushClip(FSlateClippingZone(InFillAreaGeometry.ToPaintGeometry(BandSize, FSlateLayoutTransform(BandOffset))));

				InDrawContent();

				OutDrawElements.PopClip();
			};

			const int32 NumCapBands = ComputeNumCapSegments(ProceduralArcSegmentAngle);

			for (int32 Band = 0; Band < NumCapBands; ++Band)
			{
				const float NearDepth = ComputeCapDepth(Frame.CornerRadius, Band, NumCapBands);
				const float FarDepth  = ComputeCapDepth(Frame.CornerRadius, Band + 1, NumCapBands);

				// Travel-start cap, then the far cap mirrored; the inset is taken at each band's narrower end.
				DrawClippedBand(NearDepth, FarDepth, ComputeRoundedFillCrossInset(NearDepth, Frame.CornerRadius, Frame.TravelLength));
				DrawClippedBand(Frame.TravelLength - FarDepth, Frame.TravelLength - NearDepth, ComputeRoundedFillCrossInset(Frame.TravelLength - NearDepth, Frame.CornerRadius, Frame.TravelLength));
			}

			// Straight middle.
			DrawClippedBand(Frame.CornerRadius, Frame.TravelLength - Frame.CornerRadius, 0.0f);

			return InLayerId;
		}

		// Slate stops for a full-area MakeGradient.
		// Stops are authored 0 (low) .. 1 (full); a vertical direction puts the low end at the bottom.
		// Invert and add back-to-front to keep the gradient axis ascending.
		TArray<FSlateGradientStop> BuildSlateGradientStops(const TArray<FAudioWidgetToolkitGradientStop>& InStops, const bool bInGradientVertical, const FVector2f& InLocalSize, const FLinearColor& InTint)
		{
			TArray<FSlateGradientStop> SlateStops;
			SlateStops.Reserve(InStops.Num());

			for (int32 Index = 0; Index < InStops.Num(); ++Index)
			{
				const FAudioWidgetToolkitGradientStop& Stop = bInGradientVertical ? InStops[InStops.Num() - 1 - Index] : InStops[Index];
				const float Fraction = bInGradientVertical ? (1.0f - Stop.Position) : Stop.Position;

				SlateStops.Add(FSlateGradientStop(InLocalSize * Fraction, InTint * Stop.Color));
			}

			return SlateStops;
		}

		// The rounded-box shader does not clamp the radii; keep the two caps from overlapping on thin fills.
		float ClampCornerRadiusToArea(const float InCornerRadius, const FVector2f& InLocalSize)
		{
			return FMath::Min3(InCornerRadius, static_cast<float>(InLocalSize.X) * 0.5f, static_cast<float>(InLocalSize.Y) * 0.5f);
		}

		// Draws a full-area gradient revealed by clipping to the fill portion.
		// A nonzero InCornerRadius rounds the silhouette through Slate's rounded-box shader; the clip's flat leading edge is unaffected.
		int32 PaintClippedGradientFill(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InFillAreaGeometry, const FPaintGeometry& InFillGeometry, const TArray<FSlateGradientStop>& InSlateStops, const EOrientation InGradientOrientation, const float InCornerRadius, const ESlateDrawEffect InDrawEffects)
		{
			const float CornerRadius = ClampCornerRadiusToArea(InCornerRadius, InFillAreaGeometry.GetLocalSize());

			DrawClippedToFill(OutDrawElements, InFillGeometry,
				[&OutDrawElements, InLayerId, &InFillAreaGeometry, &InSlateStops, InGradientOrientation, CornerRadius, InDrawEffects]()
			{
				FSlateDrawElement::MakeGradient(
					OutDrawElements,
					InLayerId,
					InFillAreaGeometry.ToPaintGeometry(),
					InSlateStops,
					GetGradientBandAxis(InGradientOrientation),
					InDrawEffects,
					FVector4f(CornerRadius, CornerRadius, CornerRadius, CornerRadius));
			});

			return InLayerId;
		}

		// Draws the gradient fill.
		int32 PaintGradientFill(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InFillAreaGeometry, const FPaintGeometry& InFillGeometry, const FAudioToolkitFillPainterSettingsSlate& InFill, const FAudioToolkitFillPaintParams& InParams, const float InFillAmount)
		{
			const float CornerRadius = InParams.CornerRadius;
			const EAudioWidgetToolkitGradientMode GradientMode = InFill.GradientMode.Get();
			const TArray<FAudioWidgetToolkitGradientStop>& GradientStops = InFill.GradientStops.Get();

			// A radial gradient tessellates its own center-anchored mesh; MakeGradient is linear only.
			if (GradientMode == EAudioWidgetToolkitGradientMode::Radial)
			{
				// The mesh is anchored to the full fill area; a partial fill is revealed by clipping, and the clip edge is axis-aligned so it stays crisp.
				const bool bClipToFill = InFillAmount < 1.0f;

				if (bClipToFill)
				{
					OutDrawElements.PushClip(FSlateClippingZone(InFillGeometry));
				}

				PaintRadialFill(OutDrawElements, InLayerId, InFillAreaGeometry, CornerRadius, InFill.GradientEndpoint.Get(), GradientStops, InParams.WidgetStyleTint, InParams.DrawEffects);

				if (bClipToFill)
				{
					OutDrawElements.PopClip();
				}

				return InLayerId;
			}

			const EOrientation GradientOrientation = FillPainterSettingsUtils::ResolveGradientMode(GradientMode, InParams.FillOrientation);

			// Gradient anchored to the full fill area, banded along the resolved fill direction, and revealed by clipping to the fill.
			const TArray<FSlateGradientStop> SlateStops = BuildSlateGradientStops(GradientStops, GradientOrientation == Orient_Vertical, InFillAreaGeometry.GetLocalSize(), InParams.WidgetStyleTint);

			return PaintClippedGradientFill(OutDrawElements, InLayerId, InFillAreaGeometry, InFillGeometry, SlateStops, GradientOrientation, CornerRadius, InParams.DrawEffects);
		}

		// Draws the brush fill (texture or material): anchored to the full fill area and revealed through the fill portion.
		int32 PaintBrushFill(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InFillAreaGeometry, const FPaintGeometry& InFillGeometry, const FAudioToolkitFillPainterSettingsSlate& InFill, const FAudioToolkitFillPaintParams& InParams, const float InFillAmount)
		{
			// The brush's authored tint reaches the draw only through the explicit tint parameter.
			const FLinearColor BrushTint = InParams.WidgetStyleTint * InFill.Brush.TintColor.GetSpecifiedColor();
			const ESlateDrawEffect BrushDrawEffects = GetImageDrawEffects(InFill, InParams.DrawEffects);

			if (InParams.CornerRadius > 0.0f)
			{
				// Rounded corners: a copy of the brush drawn as a rounded box, so the shader masks the image with the same silhouette as the gradient path.
				// MakeBox copies the brush data into the draw element, so the local copy's lifetime is fine.
				FSlateBrush RoundedBrush = InFill.Brush;
				RoundedBrush.DrawAs = ESlateBrushDrawType::RoundedBox;
				RoundedBrush.OutlineSettings = FSlateBrushOutlineSettings(ClampCornerRadiusToArea(InParams.CornerRadius, InFillAreaGeometry.GetLocalSize()));

				DrawClippedToFill(OutDrawElements, InFillGeometry,
					[&OutDrawElements, InLayerId, &InFillAreaGeometry, &RoundedBrush, &BrushTint, BrushDrawEffects]()
				{
					FSlateDrawElement::MakeBox(
						OutDrawElements,
						InLayerId,
						InFillAreaGeometry.ToPaintGeometry(),
						&RoundedBrush,
						BrushDrawEffects,
						BrushTint);
				});

				return InLayerId;
			}

			DrawClippedToFill(OutDrawElements, InFillGeometry,
				[&OutDrawElements, InLayerId, &InFillAreaGeometry, &InFill, &BrushTint, BrushDrawEffects]()
			{
				FSlateDrawElement::MakeBox(
					OutDrawElements,
					InLayerId,
					InFillAreaGeometry.ToPaintGeometry(),
					&InFill.Brush,
					BrushDrawEffects,
					BrushTint);
			});

			return InLayerId;
		}

		// Draws the procedural fill: the viewport is anchored to the full fill area and revealed through the fill portion.
		// A rounded fill approximates its caps with clipped strips; a zero radius keeps the cheap single-clip path.
		int32 PaintProceduralFill(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InFillAreaGeometry, const FPaintGeometry& InFillGeometry, const FAudioToolkitFillPainterSettingsSlate& InFill, const FAudioToolkitFillPaintParams& InParams, const float InFillAmount)
		{
			const ESlateDrawEffect ViewportDrawEffects = GetImageDrawEffects(InFill, InParams.DrawEffects);

			const auto DrawViewport = [&OutDrawElements, InLayerId, &InFillAreaGeometry, &InParams, ViewportDrawEffects]()
			{
				FSlateDrawElement::MakeViewport(
					OutDrawElements,
					InLayerId,
					InFillAreaGeometry.ToPaintGeometry(),
					InParams.ProceduralViewport,
					ViewportDrawEffects,
					InParams.WidgetStyleTint);
			};

			if (InParams.CornerRadius > 0.0f)
			{
				return PaintRoundedClippedFill(OutDrawElements, InLayerId, InFillAreaGeometry, InParams.FillOrientation, InFillAmount, InParams.CornerRadius, DrawViewport);
			}

			DrawClippedToFill(OutDrawElements, InFillGeometry, DrawViewport);

			return InLayerId;
		}

		// Draws the solid fill: a rounded gradient with a flat color, or one box of the fill portion.
		int32 PaintSolidFill(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InFillAreaGeometry, const FPaintGeometry& InFillGeometry, const FAudioToolkitFillPainterSettingsSlate& InFill, const FAudioToolkitFillPaintParams& InParams, const float InFillAmount)
		{
			const FLinearColor SolidFillColor = InParams.WidgetStyleTint * GetSolidFillColor(InFill);
			const float CornerRadius = InParams.CornerRadius;

			if (CornerRadius > 0.0f)
			{
				// The rounded-box shader path needs a gradient element; two identical stops paint the flat color.
				const TArray<FSlateGradientStop> SolidStops = { FSlateGradientStop(FVector2f::ZeroVector, SolidFillColor), FSlateGradientStop(InFillAreaGeometry.GetLocalSize(), SolidFillColor) };

				return PaintClippedGradientFill(OutDrawElements, InLayerId, InFillAreaGeometry, InFillGeometry, SolidStops, InParams.FillOrientation, CornerRadius, InParams.DrawEffects);
			}

			FSlateDrawElement::MakeBox(
				OutDrawElements,
				InLayerId,
				InFillGeometry,
				GetWhiteBrush(),
				InParams.DrawEffects,
				SolidFillColor);

			return InLayerId;
		}

		int32 PaintFillByMode(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InFillAreaGeometry, const FAudioToolkitFillPainterSettingsSlate& InFill, const FAudioToolkitFillPaintParams& InParams, const float InFillAmount)
		{
			const FPaintGeometry FillGeometry = ComputeFillGeometry(InFillAreaGeometry, InParams.FillOrientation, InFillAmount);

			if (HasMultiStopGradient(InFill))
			{
				return PaintGradientFill(OutDrawElements, InLayerId, InFillAreaGeometry, FillGeometry, InFill, InParams, InFillAmount);
			}
			else if (HasPaintableBrush(InFill))
			{
				return PaintBrushFill(OutDrawElements, InLayerId, InFillAreaGeometry, FillGeometry, InFill, InParams, InFillAmount);
			}
			else if (HasProceduralModeEnabled(InFill, InParams.ProceduralViewport))
			{
				return PaintProceduralFill(OutDrawElements, InLayerId, InFillAreaGeometry, FillGeometry, InFill, InParams, InFillAmount);
			}

			return PaintSolidFill(OutDrawElements, InLayerId, InFillAreaGeometry, FillGeometry, InFill, InParams, InFillAmount);
		}
	}

	int32 FillPainter::PaintFill(FSlateWindowElementList& OutDrawElements, const int32 InLayerId, const FGeometry& InFillAreaGeometry, const FAudioToolkitFillPainterSettingsSlate& InFill, const FAudioToolkitFillPaintParams& InParams)
	{
		using namespace AudioToolkitFillPainterPrivate;

		const float FillAmount = FMath::Clamp(InParams.FillAmount, 0.0f, 1.0f);
		const float FillStart = FMath::Clamp(InParams.FillStart, 0.0f, 1.0f);

		if (!InFill.bShowFill.Get() || FillAmount <= FillStart)
		{
			return InLayerId;
		}

		if (FillStart <= 0.0f)
		{
			return PaintFillByMode(OutDrawElements, InLayerId, InFillAreaGeometry, InFill, InParams, FillAmount);
		}

		// Clipped rather than cropped, so every fill mode keeps its gradient and UVs anchored to the full area; the start edge stays square.
		const FillPainterUtils::FLocalRect StartSpan = FillPainterUtils::ComputeTravelSpanFromStart(InFillAreaGeometry.GetLocalSize(), InParams.FillOrientation, FillStart);
		OutDrawElements.PushClip(FSlateClippingZone(InFillAreaGeometry.ToPaintGeometry(StartSpan.Size, FSlateLayoutTransform(StartSpan.Offset))));

		const int32 LayerId = PaintFillByMode(OutDrawElements, InLayerId, InFillAreaGeometry, InFill, InParams, FillAmount);

		OutDrawElements.PopClip();

		return LayerId;
	}
}
