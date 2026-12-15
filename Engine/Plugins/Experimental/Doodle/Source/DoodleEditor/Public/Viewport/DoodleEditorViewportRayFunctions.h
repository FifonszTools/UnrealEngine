// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "DoodleView.h"
#include "Math/IntPoint.h"
#include "Math/IntRect.h"
#include "Math/Matrix.h"
#include "Math/Ray.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"

#define UE_API DOODLEEDITOR_API

enum EAspectRatioAxisConstraint : int;
struct FMinimalViewInfo;

namespace UE::Doodle
{

class IEditorContext;
struct FDoodleScriptPrimitiveInfo;

/** The view of a 3D viewport that points of a drawing are deprojected through */
struct FViewportRayView
{
	/** Maps view box space to the pixels that the view rect is in */
	FViewTransform Transform;

	/** Rect of the pixels that the view is rendered in */
	FIntRect ViewRect;

	/** Maps the clip space of the view to world space */
	FMatrix InvViewProjectionMatrix;
};

/** Makes the transform from view box space to the pixels of the context's viewport, which has the given size. The view rect of the context applies. */
UE_API FViewTransform MakeViewportTransform(const IEditorContext& InContext, FVector2f InViewportSize);

/** Makes the transform from view box space to the pixels of a capture of the given size. The view rect of the context doesn't apply to a capture. */
UE_API FViewTransform MakeCaptureTransform(const IEditorContext& InContext, FVector2f InCaptureSize);

/** Makes the view that the viewport of the context shows now. Unset if the context is not that of an editor viewport, if the viewport has no pixels, or if it renders in stereo. */
UE_API TOptional<FViewportRayView> MakeViewportRayView(const IEditorContext& InContext);

/**
 * Makes the view of a camera that is no longer shown, for the drawings stored with it.
 * @param InViewInfo The camera. Its FOV is horizontal and its aspect ratio is that of the viewport the FOV was read from.
 * @param InAxisConstraint Axis constraint of the viewport the drawings were made in.
 * @param InCaptureSize Size in pixels of the viewport the drawings were made in.
 * @param InViewBox View box of the drawings.
 */
UE_API FViewportRayView MakeViewportRayView(const FMinimalViewInfo& InViewInfo, EAspectRatioAxisConstraint InAxisConstraint, FIntPoint InCaptureSize, const FViewBox& InViewBox);

/** Returns the world space ray from the camera of the view through a point in view box space */
UE_API FRay DeprojectViewBoxPoint(const FViewportRayView& InView, FVector2f InPoint);

/** Returns the world space rays from the camera of the view through points in view box space, in the order of the points */
UE_API TArray<FRay> DeprojectViewBoxPoints(const FViewportRayView& InView, TConstArrayView<FVector2f> InPoints);

/**
 * Returns the points in view box space that place a primitive of any type, to deproject.
 * A rectangle returns its four corners, clockwise from the top left. An ellipse returns its center, then its right, bottom, left and top ends.
 * Every other primitive returns its points.
 */
UE_API TArray<FVector2f> GetPrimitiveRayPoints(const FDoodleScriptPrimitiveInfo& InPrimitive);

} // UE::Doodle

#undef UE_API
