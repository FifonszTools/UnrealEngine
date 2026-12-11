// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "ConvexVolume.h"
#include "Math/Vector2D.h"

class FEditorViewportClient;

/** Builds world-space selection volumes from shapes drawn in viewport pixel coordinates */
class FGaussianSplatEditorSelectionHelper
{
public:
	/** Returns the volume seen through the screen rectangle spanned by Start and End. */
	static FConvexVolume BuildConvexVolumeFromCoordinates(const FVector2D& Start, const FVector2D& End, FEditorViewportClient& ViewportClient);

	/**
	 * Returns volumes that together cover the polygon Points as seen through the viewport. A concave polygon is split into
	 * convex pieces. Returns an empty array if the polygon intersects itself.
	 */
	static TArray<FConvexVolume> BuildConvexVolumesFromPoints(TArray<FVector2D> Points, FEditorViewportClient& ViewportClient);

	/** Returns true if any two non-adjacent edges of Points cross. bAllowLooping includes the edge from the last point to the first. */
	static bool IsPolygonSelfIntersecting(const TArray<FVector2D>& Points, bool bAllowLooping);
};
