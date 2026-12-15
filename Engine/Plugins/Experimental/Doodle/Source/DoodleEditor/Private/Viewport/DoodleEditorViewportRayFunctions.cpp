// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Viewport/DoodleEditorViewportRayFunctions.h"
#include "Camera/CameraTypes.h"
#include "DoodleSlateViewportFunctions.h"
#include "EditorViewportClient.h"
#include "Engine/Engine.h"
#include "Engine/EngineTypes.h"
#include "Math/InverseRotationMatrix.h"
#include "Math/Plane.h"
#include "Math/Vector.h"
#include "Modes/DoodleEditorContext.h"
#include "SceneView.h"
#include "Scripting/DoodleScriptTypes.h"
#include "SDoodleSlateCanvas.h"
#include "SEditorViewport.h"
#include "Slate/SceneViewport.h"
#include "Templates/SharedPointer.h"
#include "Viewport/DoodleEditorViewportFunctions.h"

namespace UE::Doodle
{

FViewTransform MakeViewportTransform(const IEditorContext& InContext, FVector2f InViewportSize)
{
	FViewport Viewport{ .Position = FVector2f::ZeroVector, .Size = InViewportSize };
	if (const TOptional<FViewRect> ViewRect = InContext.GetViewRect())
	{
		Viewport = FViewport{ .Position = ViewRect->Position * InViewportSize, .Size = ViewRect->Size * InViewportSize };
	}

	return FViewTransform(
		{
			.ViewBox = InContext.GetViewBox().Get(SSlateCanvas::GetDefaultViewBox()),
			.Viewport = Viewport,
			.SizeMode = InContext.GetSizeMode(),
		});
}

FViewTransform MakeCaptureTransform(const IEditorContext& InContext, FVector2f InCaptureSize)
{
	return FViewTransform(
		{
			.ViewBox = InContext.GetViewBox().Get(SSlateCanvas::GetDefaultViewBox()),
			.Viewport = { .Position = FVector2f::ZeroVector, .Size = InCaptureSize },
			.SizeMode = InContext.GetSizeMode(),
		});
}

TOptional<FViewportRayView> MakeViewportRayView(const IEditorContext& InContext)
{
	const TSharedPtr<SEditorViewport> Viewport = FindEditorViewport(InContext);
	if (!Viewport.IsValid())
	{
		return {};
	}

	const TSharedPtr<FEditorViewportClient> ViewportClient = Viewport->GetViewportClient();
	const TSharedPtr<FSceneViewport> SceneViewport = Viewport->GetSceneViewport();
	if (!ViewportClient.IsValid() || !SceneViewport.IsValid())
	{
		return {};
	}

	const FIntPoint Size = SceneViewport->GetSizeXY();
	if (Size.X <= 0 || Size.Y <= 0)
	{
		return {};
	}

	// The view made here is monoscopic, so it does not match what a stereo viewport shows
	if (GEngine && GEngine->IsStereoscopic3D(SceneViewport.Get()))
	{
		return {};
	}

	FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(SceneViewport.Get(), ViewportClient->GetScene(), ViewportClient->EngineShowFlags)
		.SetRealtimeUpdate(ViewportClient->IsRealtime()));

	// The depth range of an orthographic view depends on the view mode
	ViewFamily.ViewMode = ViewportClient->GetViewMode();

	const FSceneView* const View = ViewportClient->CalcSceneView(&ViewFamily);
	if (!View)
	{
		return {};
	}

	return FViewportRayView
		{
			.Transform = MakeViewportTransform(InContext, FVector2f(Size)),
			.ViewRect = View->UnscaledViewRect,
			.InvViewProjectionMatrix = View->ViewMatrices.GetClipToWorld(),
		};
}

FViewportRayView MakeViewportRayView(const FMinimalViewInfo& InViewInfo, EAspectRatioAxisConstraint InAxisConstraint, FIntPoint InCaptureSize, const FViewBox& InViewBox)
{
	// A size of zero has no aspect ratio to make a projection with
	const FIntPoint CaptureSize = InCaptureSize.ComponentMax(FIntPoint(1, 1));

	// The projection can change the view info, for example for an orthographic view
	FMinimalViewInfo ViewInfo = InViewInfo;
	const EAspectRatioAxisConstraint AxisConstraint = ViewInfo.AspectRatioAxisConstraint.Get(InAxisConstraint);

	FSceneViewProjectionData ProjectionData;
	ProjectionData.ViewOrigin = ViewInfo.Location;
	ProjectionData.ViewRotationMatrix = FInverseRotationMatrix(ViewInfo.Rotation) * FMatrix(
		FPlane(0, 0, 1, 0),
		FPlane(1, 0, 0, 0),
		FPlane(0, 1, 0, 0),
		FPlane(0, 0, 0, 1));
	ProjectionData.SetViewRectangle(FIntRect(FIntPoint::ZeroValue, CaptureSize));

	FMinimalViewInfo::CalculateProjectionMatrixGivenViewRectangle(ViewInfo, AxisConstraint, ProjectionData.GetViewRect(), ProjectionData);

	return FViewportRayView
		{
			.Transform = FViewTransform(
				{
					.ViewBox = InViewBox,
					.Viewport = { .Position = FVector2f::ZeroVector, .Size = FVector2f(CaptureSize) },
					.SizeMode = GetViewportSizeMode(AxisConstraint, CaptureSize),
				}),
			.ViewRect = ProjectionData.GetConstrainedViewRect(),
			.InvViewProjectionMatrix = ProjectionData.ComputeViewProjectionMatrix().Inverse(),
		};
}

FRay DeprojectViewBoxPoint(const FViewportRayView& InView, FVector2f InPoint)
{
	const FVector2f Pixel = InView.Transform.TransformPoint(InPoint);

	FVector Origin = FVector::ZeroVector;
	FVector Direction = FVector::ForwardVector;
	FSceneView::DeprojectScreenToWorld(FVector2D(Pixel), InView.ViewRect, InView.InvViewProjectionMatrix, Origin, Direction);
	return FRay(Origin, Direction, /*bDirectionIsNormalized*/true);
}

TArray<FRay> DeprojectViewBoxPoints(const FViewportRayView& InView, TConstArrayView<FVector2f> InPoints)
{
	TArray<FRay> Rays;
	Rays.Reserve(InPoints.Num());
	for (const FVector2f& Point : InPoints)
	{
		Rays.Add(DeprojectViewBoxPoint(InView, Point));
	}
	return Rays;
}

TArray<FVector2f> GetPrimitiveRayPoints(const FDoodleScriptPrimitiveInfo& InPrimitive)
{
	TArray<FVector2f> Points;
	if (InPrimitive.Points.IsEmpty())
	{
		return Points;
	}

	const FVector2f First(InPrimitive.Points[0]);
	const FVector2f Size(InPrimitive.Size);

	switch (InPrimitive.Type)
	{
	case EDoodleScriptPrimitiveType::Rectangle:
		Points =
			{
				First,
				First + FVector2f(Size.X, 0.f),
				First + Size,
				First + FVector2f(0.f, Size.Y),
			};
		break;

	case EDoodleScriptPrimitiveType::Ellipse:
		Points =
			{
				First,
				First + FVector2f(Size.X, 0.f),
				First + FVector2f(0.f, Size.Y),
				First - FVector2f(Size.X, 0.f),
				First - FVector2f(0.f, Size.Y),
			};
		break;

	default:
		Points.Reserve(InPrimitive.Points.Num());
		for (const FVector2D& Point : InPrimitive.Points)
		{
			Points.Add(FVector2f(Point));
		}
		break;
	}
	return Points;
}

} // UE::Doodle
